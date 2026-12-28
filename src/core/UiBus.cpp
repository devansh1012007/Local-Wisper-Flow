#include "core/UiBus.h"

#include <cstddef>
#include <utility>

namespace {

// Issue #200: the status lines cross the seqlock as per-byte relaxed atomics
// (see StatusSnapshot in UiBus.h for why). The shared N ties the plain
// source array and the atomic destination array to the same size at compile
// time. The ordering of each byte access is relaxed on purpose: the seqlock's
// fences in Publish/Read carry the synchronisation, not the individual bytes.
template <std::size_t N>
void StoreLine(std::array<std::atomic<char>, N>& destination, const char (&source)[N]) {
    for (std::size_t i = 0; i < N; ++i) {
        destination[i].store(source[i], std::memory_order_relaxed);
    }
}

// Copies N - 1 bytes and always terminates the result, so a full N-byte line
// cannot reach a caller as an unterminated string.
template <std::size_t N>
void LoadLine(char (&destination)[N], const std::array<std::atomic<char>, N>& source) {
    for (std::size_t i = 0; i + 1 < N; ++i) {
        destination[i] = source[i].load(std::memory_order_relaxed);
    }
    destination[N - 1] = '\0';
}

}  // namespace

// Issue #200 (DECISION): the seqlock protocol in Publish/Read is built on
// std::atomic_thread_fence, and GCC's -Wtsan (on by default under
// -fsanitize=thread) reports every call as "'atomic_thread_fence' is not
// supported with '-fsanitize=thread'": ThreadSanitizer tracks happens-before
// through atomic loads and stores only and cannot model what a fence
// synchronises. The fences are kept - they carry the ordering contract, and
// dropping them for a sanitizer build would test a different program than
// the one that ships - so the warning is ignored for exactly these two
// functions, the only fence users in src/, and the contract is proven by the
// arm64 CI leg (a weakly-ordered CPU) rather than the TSan leg. Guarded to
// GCC, the compiler of the CI TSan leg, so an unknown warning name cannot
// itself warn under another compiler.
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wtsan"
#endif

void StatusSnapshot::Publish(const StatusSnapshotValue& value) {
    // INVARIANT: one writer at a time (the contract is stated on the
    // declaration in UiBus.h). The next sequence is derived from a relaxed
    // load, so concurrent Publish calls would pick the same base and
    // interleave their data stores. The single production publisher is the
    // main thread of the Windows GUI, from its event loop (src/main.cpp,
    // through UiBus::PublishStatus); the Linux daemon has no publisher and
    // the engine thread never publishes.
    const std::uint32_t sequence = seq_.load(std::memory_order_relaxed);

    // Issue #200: the odd "writing" marker must become visible BEFORE the
    // data stores below. A release store cannot express that: it orders only
    // what is sequenced before it (the release synchronises with the acquire
    // that reads its value, [atomics.order]) and leaves the later relaxed
    // stores unconstrained. On a weakly-ordered CPU the new data could then
    // be observed while seq_ still read even, and a reader accepted a torn
    // snapshot (before == after). This is the diagnosis of issue #200, whose
    // first arm64 CI run (52397384696) failed "#54: snapshot reads are never
    // torn while the engine line is republished"; x86's total store order
    // hid it.
    //
    // DECISION: relaxed marker followed by a release fence. A release fence
    // synchronises with an acquire fence that is preceded by a read of a
    // value written after the fence ([atomics.fences]); Read() ends with a
    // seq_cst (hence acquire) fence before re-reading seq_, so a reader that
    // observed any data store below makes its second seq_ load take the odd
    // marker's value or a later one - the candidate is retried instead of
    // returned. release, not seq_cst: the writer only needs its own stores
    // ordered; the read side supplies the acquire half. Every data access is
    // an atomic operation on an atomic object, the two status lines included
    // (per-byte relaxed atomics, StoreLine/LoadLine), which is what that
    // rule needs; as plain char arrays copied with memcpy the reader's copy
    // was a data race ([intro.races]) with the next publication's copy.
    seq_.store(sequence + 1, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);

    state_.store(value.state, std::memory_order_relaxed);
    audio_level_.store(value.audio_level, std::memory_order_relaxed);
    error_code_.store(value.error_code, std::memory_order_relaxed);
    error_counter_.store(value.error_counter, std::memory_order_relaxed);
    error_timestamp_.store(value.error_timestamp, std::memory_order_relaxed);
    mode_.store(value.mode, std::memory_order_relaxed);
    enabled_.store(value.enabled, std::memory_order_relaxed);
    StoreLine(error_message_, value.error_message);
    message_valid_.store(true, std::memory_order_relaxed);
    // Issue #54: the engine-status line rides the same publish; valid=false
    // clears a previous line (no decision recorded yet this session).
    engine_valid_.store(value.engine_valid, std::memory_order_relaxed);
    StoreLine(engine_line_, value.engine_line);

    // Even marker: the release store orders every data store above before
    // it, so a reader whose first seq_ load takes this value (an acquiring
    // load, [atomics.order]) sees the complete snapshot.
    seq_.store(sequence + 2, std::memory_order_release);
}

StatusSnapshotValue StatusSnapshot::Read() const {
    StatusSnapshotValue value;
    for (;;) {
        // Issue #200: seqlock read side, the standard pattern; it pairs with
        // the release fence in Publish and is sufficient on weakly-ordered
        // CPUs. `before` is an acquiring load, so the data loads below cannot
        // observe a publication older than the one it names. Every data load
        // is a relaxed atomic load, which is what the acquire half of the
        // writer's release fence needs ([atomics.fences]): a data load that
        // read a store from a publication begun after `before` makes the
        // after-load take that publication's odd marker or a later value, so
        // before != after and the candidate is retried. Only before == after
        // (even) is returned.
        const std::uint32_t before = seq_.load(std::memory_order_seq_cst);
        if (before % 2 != 0) {
            continue;
        }
        std::atomic_thread_fence(std::memory_order_seq_cst);
        value.state = state_.load(std::memory_order_relaxed);
        value.audio_level = audio_level_.load(std::memory_order_relaxed);
        value.error_code = error_code_.load(std::memory_order_relaxed);
        value.error_counter = error_counter_.load(std::memory_order_relaxed);
        value.error_timestamp = error_timestamp_.load(std::memory_order_relaxed);
        value.mode = mode_.load(std::memory_order_relaxed);
        value.enabled = enabled_.load(std::memory_order_relaxed);
        value.error_message[0] = '\0';
        if (message_valid_.load(std::memory_order_relaxed)) {
            LoadLine(value.error_message, error_message_);
        }
        // Issue #54: the engine-status line (mirrors error_message's read).
        value.engine_valid = engine_valid_.load(std::memory_order_relaxed);
        value.engine_line[0] = '\0';
        if (value.engine_valid) {
            LoadLine(value.engine_line, engine_line_);
        }
        std::atomic_thread_fence(std::memory_order_seq_cst);
        const std::uint32_t after = seq_.load(std::memory_order_seq_cst);
        if (before == after) {
            return value;
        }
    }
}

#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic pop
#endif

void UiBus::PostCommand(UiCommandType type, std::string payload) {
    UiCommand command;
    command.type = type;
    command.payload = std::move(payload);
    commands_.Push(std::move(command));
}

bool UiBus::PollCommand(UiCommand& out) {
    std::optional<UiCommand> command = commands_.PopFor(0);
    if (!command) {
        return false;
    }
    out = std::move(*command);
    return true;
}

void UiBus::CloseCommands() {
    commands_.Close();
}

void UiBus::PublishStatus(const StatusSnapshotValue& value) {
    snapshot_.Publish(value);
}

StatusSnapshotValue UiBus::ReadStatus() const {
    return snapshot_.Read();
}
