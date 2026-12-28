#pragma once

#include <atomic>

// Issue #39 seam (2026-12-26): the cancel watcher of the Windows HTTP
// client closes the blocking request's handle from its poll thread. The
// Windows HTTP stack's documented handle semantics make the closed value
// invalid - it may even be recycled and handed back by a later open, so
// every call the requesting thread makes on it after the close is
// undefined (it can even act on an unrelated re-opened handle). For a
// synchronous request that same close IS the documented abort path (the
// blocked call then fails with the stack's cancellation error), so the
// close itself stays; the race to fix is every later use of the closed
// value by the requesting thread.
//
// The bookkeeping that makes that safe is pure state and lives here so it
// compiles and is pinned on every platform (the Windows client is its
// only production consumer): a three-state machine whose transitions are
// single compare-exchanges out of the armed state, so the aborting side
// publishes the cancel BEFORE closing and exactly one side ever closes
// the handle:
//
//   Armed ── watcher claims ──> Aborted (the watcher closes the handle;
//                               the requester must skip every further
//                               handle call and surface the request as
//                               cancelled)
//     └── requester claims ──> Closed (the requester closes the handle;
//                               a late watcher does nothing)
//
// Whichever claim runs first wins; the other side then observes a terminal
// state, so a double cancel, or a cancel racing the normal teardown, can
// never produce a second close.
class CancelGuard {
public:
    // Watcher side: claim the abort. True exactly once, for the caller
    // that moves the state Armed -> Aborted; that caller owns the handle's
    // close and performs it only after this claim has been published (the
    // requester's pre-call checks may observe the abort before the close
    // completes). False when the requester already claimed the close
    // (Closed) or when a repeated cancel finds the state already Aborted -
    // no second close ever happens.
    bool ClaimAbort() {
        State expected = State::kArmed;
        return state_.compare_exchange_strong(expected, State::kAborted,
                                              std::memory_order_acq_rel);
    }

    // Requester side, before EVERY call that uses the shared handle: true
    // once the watcher claimed the abort - skip the call (and all further
    // handle use) and surface the request as cancelled.
    bool Aborted() const {
        return state_.load(std::memory_order_acquire) == State::kAborted;
    }

    // Requester side close claim, at the request's teardown: true only
    // when the watcher never claimed the abort (Armed -> Closed) - the
    // requester closes the handle. False when the watcher owns (or has
    // already performed) the close - the requester must not touch the
    // handle.
    bool ClaimClose() {
        State expected = State::kArmed;
        return state_.compare_exchange_strong(expected, State::kClosed,
                                              std::memory_order_acq_rel);
    }

private:
    enum class State { kArmed, kAborted, kClosed };
    std::atomic<State> state_{State::kArmed};
};
