#include <doctest/doctest.h>

#include "audio/AudioRing.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <sstream>
#include <thread>
#include <vector>

namespace {

std::vector<float> Ramped(std::size_t count, float base) {
    std::vector<float> out(count);
    for (std::size_t i = 0; i < count; ++i) {
        out[i] = base + static_cast<float>(i);
    }
    return out;
}

}  // namespace

TEST_CASE("audio ring: capacity rounds up to a power of two") {
    CHECK(AudioRing::RoundCapacity(1) == 1);
    CHECK(AudioRing::RoundCapacity(2) == 2);
    CHECK(AudioRing::RoundCapacity(3) == 4);
    CHECK(AudioRing::RoundCapacity(496000) == 524288);
    AudioRing ring(1000);
    CHECK(ring.Capacity() == 1024);
    CHECK(ring.Empty());
}

TEST_CASE("audio ring: writes and reads preserve order across wraparound") {
    AudioRing ring(8);  // capacity 8, forces several wraps
    const std::vector<float> first = Ramped(6, 1.0f);
    const std::vector<float> second = Ramped(6, 10.0f);
    REQUIRE(ring.TryWrite(first.data(), first.size()) == 6);

    std::vector<float> out(6);
    REQUIRE(ring.Read(out.data(), 6) == 6);
    CHECK(out == first);

    // The second write starts past the midpoint and wraps the ring.
    REQUIRE(ring.TryWrite(second.data(), second.size()) == 6);
    std::fill(out.begin(), out.end(), 0.0f);
    REQUIRE(ring.Read(out.data(), 6) == 6);
    CHECK(out == second);
    CHECK(ring.Empty());
}

TEST_CASE("audio ring: reads return short when fewer frames are available") {
    AudioRing ring(16);
    const std::vector<float> chunk = Ramped(5, 1.0f);
    REQUIRE(ring.TryWrite(chunk.data(), chunk.size()) == 5);

    std::vector<float> out(8);
    REQUIRE(ring.Read(out.data(), out.size()) == 5);
    CHECK(std::equal(chunk.begin(), chunk.end(), out.begin()));
    CHECK(ring.Read(out.data(), out.size()) == 0);  // drained
}

TEST_CASE("audio ring: a full ring drops the NEW frames and counts them") {
    // Issue #31's documented overflow policy: a full ring means the consumer
    // stalled, so the newest frames are dropped (the queued head's ordering
    // and the consumer's raw-sample bookkeeping stay intact) and the drop is
    // counted for observability.
    AudioRing ring(4);
    const std::vector<float> a = Ramped(4, 1.0f);
    const std::vector<float> b = Ramped(3, 5.0f);
    REQUIRE(ring.TryWrite(a.data(), a.size()) == 4);
    CHECK(ring.Dropped() == 0);
    CHECK(ring.TryWrite(b.data(), b.size()) == 0);  // nothing fits
    CHECK(ring.Dropped() == 3);

    // The queued head is intact and still in order.
    std::vector<float> out(4);
    REQUIRE(ring.Read(out.data(), 4) == 4);
    CHECK(out == a);

    // Space freed by the read accepts new frames again.
    const std::vector<float> c = Ramped(2, 9.0f);
    REQUIRE(ring.TryWrite(c.data(), c.size()) == 2);
    CHECK(ring.Dropped() == 3);  // monotonic, no reset
}

TEST_CASE("audio ring: a partial write reports the written prefix and the drop") {
    AudioRing ring(4);
    const std::vector<float> a = Ramped(3, 1.0f);
    REQUIRE(ring.TryWrite(a.data(), a.size()) == 3);
    const std::vector<float> b = Ramped(4, 10.0f);
    const std::size_t written = ring.TryWrite(b.data(), b.size());
    REQUIRE(written == 1);          // one slot fits
    CHECK(ring.Dropped() == 3);     // three dropped
    std::vector<float> out(4);
    REQUIRE(ring.Read(out.data(), 4) == 4);
    CHECK(out[0] == doctest::Approx(1.0f));
    CHECK(out[1] == doctest::Approx(2.0f));
    CHECK(out[2] == doctest::Approx(3.0f));
    CHECK(out[3] == doctest::Approx(10.0f));  // the written prefix of b
}

TEST_CASE("audio ring: spsc transport across two threads moves every sample") {
    // The engine's production shape: one producer thread (the real-time
    // callback stand-in), one consumer thread (the worker stand-in).
    // MSVC (C3493): a no-default-capture lambda that names an enclosing
    // constexpr local demands an explicit capture, so both thread lambdas
    // below carry kTotal by value (GCC/Clang accept the un-captured
    // constant-fold too; the capture keeps all three compilers happy).
    constexpr std::size_t kTotal = 20000;
    constexpr std::size_t kCapacity = 64;  // tiny on purpose: constant wrap
    AudioRing ring(kCapacity);

    std::atomic<bool> producer_done{false};
    std::thread producer([&ring, &producer_done, kTotal] {
        const std::vector<float> chunk = Ramped(17, 0.0f);  // odd size, wraps ragged
        std::size_t sent = 0;
        while (sent < kTotal) {
            const std::size_t n = std::min<std::size_t>(chunk.size(), kTotal - sent);
            // Gate the write on approximate free space (the producer's view
            // is conservative: only it shrinks free space and Size()
            // over-estimates occupancy against a stale read index), so the
            // attempt always fits whole. This is NOT the real-time
            // discipline - the production callback never retries and lets a
            // full ring drop the tail - it is what keeps this pin
            // drop-free so "every sample" is checkable below. Advancing by
            // the written count (not assuming all-or-nothing) is what a
            // stream-correct producer does with TryWrite's contract.
            if (ring.Capacity() - ring.Size() < n) {
                // The consumer owns the drain here; a full tiny ring just
                // means it has not caught up yet - yield instead of spinning
                // so a single-core scheduler still interleaves both sides.
                std::this_thread::yield();
                continue;
            }
            sent += ring.TryWrite(chunk.data(), n);
        }
        producer_done.store(true, std::memory_order_release);
    });

    std::vector<float> received;
    received.reserve(kTotal);
    std::thread consumer([&ring, &producer_done, &received, kTotal] {
        float scratch[32];
        while (received.size() < kTotal) {
            const std::size_t n = ring.Read(scratch, sizeof(scratch) / sizeof(scratch[0]));
            received.insert(received.end(), scratch, scratch + n);
            if (n == 0) {
                // Nothing to read right now: if the producer is finished and
                // the ring is empty, nothing more can ever arrive (a drop
                // would show up in the Dropped() pin below).
                if (producer_done.load(std::memory_order_acquire) && ring.Empty()) {
                    break;
                }
                std::this_thread::yield();
            }
        }
    });

    producer.join();
    consumer.join();

    REQUIRE(received.size() == kTotal);
    CHECK(ring.Dropped() == 0);
    // Content: chunk i of 17 carries base 0..16 repeatedly - verify every
    // sample crossed intact.
    for (std::size_t i = 0; i < received.size(); ++i) {
        const float expected = static_cast<float>(i % 17);
        if (received[i] != expected) {
            std::ostringstream oss;
            oss << "sample " << i << " expected " << expected << ", got " << received[i];
            FAIL(oss.str().c_str());
        }
    }
}
