#pragma once

// Issue #31 (VAD off the real-time audio thread): the shared, preallocated,
// single-producer/single-consumer sample ring that moves raw capture frames
// off the audio callback onto a worker thread.
//
// Roles (the engine transport):
//   producer  - the real-time audio callback (MiniaudioCapture::DataCallback
//               -> DictationEngine::OnAudioChunk): a lock-free, allocation-
//               free TryWrite of the incoming frames and nothing else.
//   consumer  - the engine worker (DictationEngine::DrainAudio): pops the
//               frames and runs every piece of per-chunk work the callback
//               used to run inline (VAD scoring, span anchors, tone skip,
//               energy bookkeeping, session accumulation, FSM triggers).
//
// Concurrency contract:
//   * ONE producer thread and ONE consumer thread at any instant. The
//     producer must never block: TryWrite never locks, never allocates and
//     never waits - it writes what fits and counts the rest as dropped.
//   * The consumer may move between threads only through a happens-before
//     edge (thread join/start); concurrent consumers must be serialized by
//     the caller (the engine serializes its drains with drain_mutex_ because
//     a caller-driven ProcessOne() engine can Tick on the caller's thread
//     while the worker's Run() loop Ticks too).
//   * Indices are monotonic uint64 counters; the buffer position is
//     index & mask (capacity is rounded up to a power of two). The producer
//     publishes write_index_ with release, the consumer publishes read_index_
//     with release, and each side acquires the other's index before touching
//     the buffer - the classic Lamport SPSC discipline TSan models cleanly.
//
// Overflow policy (documented per issue #31): a full ring means the consumer
// (worker) stalled, so the ring DROPS THE NEW frames and bumps a dropped
// counter instead of overwriting the oldest. Rationale: the already-queued
// head of the stream is aligned with the consumer's session bookkeeping
// (tone masks, raw-sample span anchors, total_samples_), so overwriting the
// oldest would tear that alignment mid-stream, while dropping the newest
// only loses the stall window's tail and keeps ordering intact. The dropped
// counter is the observable "worker fell behind" signal.
//
// Pure in-memory transport: no files, no network (src/audio hygiene).

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <vector>

class AudioRing {
public:
    // Rounds a minimum sample capacity up to a power of two so the buffer
    // position can use a mask instead of a division (bounded by half the
    // index type's range so the monotonic counters can never wrap it).
    static std::size_t RoundCapacity(std::size_t minimum_samples) {
        std::size_t capacity = 1;
        const std::size_t ceiling =
            std::size_t{1} << (std::numeric_limits<std::size_t>::digits / 2);
        while (capacity < minimum_samples && capacity < ceiling) {
            capacity <<= 1;
        }
        return capacity < minimum_samples ? 0 : capacity;
    }

    explicit AudioRing(std::size_t minimum_samples)
        : buffer_(RoundCapacity(minimum_samples), 0.0f),
          capacity_(buffer_.size()),
          mask_(capacity_ - 1) {}

    AudioRing(const AudioRing&) = delete;
    AudioRing& operator=(const AudioRing&) = delete;

    // Producer side (real-time thread). Writes as many of `count` frames as
    // fit; the remainder is counted in Dropped(). Returns the number of
    // frames actually written (callers that need the drop count read
    // Dropped() themselves). Never blocks, never allocates, never throws.
    std::size_t TryWrite(const float* samples, std::size_t count) {
        if (count == 0) {
            return 0;
        }
        const std::uint64_t write = write_index_.load(std::memory_order_relaxed);
        const std::uint64_t read = read_index_.load(std::memory_order_acquire);
        const std::uint64_t used = write - read;
        const std::size_t free = capacity_ > used ? capacity_ - static_cast<std::size_t>(used) : 0;
        const std::size_t n = count < free ? count : free;
        CopyIn(samples, n, write);
        if (count > n) {
            dropped_.fetch_add(count - n, std::memory_order_relaxed);
        }
        write_index_.store(write + n, std::memory_order_release);
        return n;
    }

    // Consumer side (worker). Pops up to `max` frames into `dst` (oldest
    // first). Returns the number of frames read; 0 means the ring is empty.
    std::size_t Read(float* dst, std::size_t max) {
        if (max == 0) {
            return 0;
        }
        const std::uint64_t write = write_index_.load(std::memory_order_acquire);
        const std::uint64_t read = read_index_.load(std::memory_order_relaxed);
        const std::uint64_t available = write - read;
        const std::size_t n =
            max < available ? max : static_cast<std::size_t>(available);
        if (n == 0) {
            return 0;
        }
        CopyOut(dst, n, read);
        read_index_.store(read + n, std::memory_order_release);
        return n;
    }

    // Approximate occupancy (the producer/consumer pair can observe a
    // slightly stale opposite index; exact enough for sizing and tests).
    std::size_t Size() const {
        const std::uint64_t write = write_index_.load(std::memory_order_acquire);
        const std::uint64_t read = read_index_.load(std::memory_order_acquire);
        return static_cast<std::size_t>(write - read);
    }

    bool Empty() const { return Size() == 0; }

    // The power-of-two capacity actually allocated (>= the requested
    // minimum; see RoundCapacity).
    std::size_t Capacity() const { return capacity_; }

    // Total frames ever dropped by a full ring (monotonic; the consumer
    // reads deltas to report stalls, so no reset is offered).
    std::uint64_t Dropped() const { return dropped_.load(std::memory_order_relaxed); }

private:
    void CopyIn(const float* samples, std::size_t count, std::uint64_t write) {
        const std::size_t pos = static_cast<std::size_t>(write & mask_);
        const std::size_t first = count < capacity_ - pos ? count : capacity_ - pos;
        std::memcpy(buffer_.data() + pos, samples, first * sizeof(float));
        if (count > first) {
            std::memcpy(buffer_.data(), samples + first, (count - first) * sizeof(float));
        }
    }

    void CopyOut(float* dst, std::size_t count, std::uint64_t read) const {
        const std::size_t pos = static_cast<std::size_t>(read & mask_);
        const std::size_t first = count < capacity_ - pos ? count : capacity_ - pos;
        std::memcpy(dst, buffer_.data() + pos, first * sizeof(float));
        if (count > first) {
            std::memcpy(dst + first, buffer_.data(), (count - first) * sizeof(float));
        }
    }

    std::vector<float> buffer_;
    std::size_t capacity_;
    std::size_t mask_;
    // Monotonic sample counters (never wrapped back; uint64 at 48 kHz lives
    // for ~6 million years). Each index is written by its owning thread only
    // and rides an atomic so the opposite side's acquire load pairs with the
    // release store that publishes the buffer contents.
    std::atomic<std::uint64_t> write_index_{0};  // producer-owned
    std::atomic<std::uint64_t> read_index_{0};   // consumer-owned
    std::atomic<std::uint64_t> dropped_{0};
    static_assert(std::atomic<std::uint64_t>::is_always_lock_free,
                  "the RT audio path depends on lock-free ring indices");
};
