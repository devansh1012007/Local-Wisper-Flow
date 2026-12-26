// Issue #39 regression pins: the cancel watcher of the Windows HTTP client
// closes the blocking request's handle from its poll thread while the
// requesting thread is still running the transfer. Microsoft's documented
// handle semantics make a closed handle invalid - the value may even be
// recycled and handed to a later open, so every call the requester makes on
// it after the close is undefined. Closing IS the documented abort path for
// a synchronous request (the blocked call then fails with the stack's
// cancellation error); the fix keeps the close and guards the bookkeeping
// around it: the watcher claims the abort FIRST (published via the guard's
// compare-exchange), only then closes, and exactly one side ever closes.
//
// The pure half is src/stt/cloud/CancelGuard.h; these pins drive it with
// fakes (the Windows TU itself is never compiled on this box - the G3 zig
// type-check is its compile gate). The scripted runs below mirror the
// decision flow the Windows client executes: a pre-call check before every
// handle use, a watcher tick that claims-then-closes, and a teardown that
// closes only when it wins the claim.

#include "stt/cloud/CancelGuard.h"

#include <doctest/doctest.h>

#include <atomic>
#include <chrono>
#include <thread>

namespace {

// Fake of the blocking client's shared request handle: counts uses and
// closes so the pins assert the full contract - never used again once the
// watcher aborted, closed exactly once, by exactly one side.
class FakeHandle {
public:
    void Use() { uses_.fetch_add(1, std::memory_order_relaxed); }
    void Close() {
        closes_.fetch_add(1, std::memory_order_relaxed);
        closed_.store(true, std::memory_order_relaxed);
    }
    bool Closed() const { return closed_.load(std::memory_order_relaxed); }
    int Uses() const { return uses_.load(std::memory_order_relaxed); }
    int Closes() const { return closes_.load(std::memory_order_relaxed); }

private:
    std::atomic<int> uses_{0};
    std::atomic<int> closes_{0};
    std::atomic<bool> closed_{false};
};

// One scripted request: the requester attempts `steps` pre-call-guarded
// handle uses and then its teardown close claim. cancel_at selects which
// watcher tick observes the token: -1 never cancels; a value in
// [0, steps) fires just before that step's pre-call check; `steps` fires
// between the last step and the teardown claim; `steps + 1` fires only
// after the requester's teardown.
struct RequestRun {
    bool cancelled = false;       // the requester observed the abort
    int handle_uses = 0;          // handle uses the requester performed
    bool requester_closed = false;
    bool watcher_closed = false;
};

RequestRun SimulateRequest(int steps, int cancel_at) {
    CancelGuard guard;
    FakeHandle handle;
    RequestRun run;

    // One CancelWatcher::Poll iteration that observed the token: the claim
    // happens first; only the claim winner closes, exactly once.
    auto watcher_on_cancel = [&]() {
        if (guard.ClaimAbort()) {
            handle.Close();
            run.watcher_closed = true;
        }
    };

    for (int step = 0; step < steps; ++step) {
        if (cancel_at == step) {
            watcher_on_cancel();
        }
        // The requester's pre-call check - the exact one the Windows
        // client makes before every call on the shared handle.
        if (guard.Aborted()) {
            run.cancelled = true;
            break;
        }
        handle.Use();
        ++run.handle_uses;
    }
    if (cancel_at == steps) {
        watcher_on_cancel();
    }
    if (guard.ClaimClose()) {
        handle.Close();
        run.requester_closed = true;
    }
    if (cancel_at == steps + 1) {
        watcher_on_cancel();
    }

    // Contract for every scripted run: closed exactly once, by exactly one
    // side, and the handle only used while the guard was still armed.
    if (run.watcher_closed || run.requester_closed) {
        REQUIRE(handle.Closed());
    }
    REQUIRE(handle.Closes() <= 1);
    return run;
}

}  // namespace

TEST_CASE("no cancel: the requester runs every step and closes once") {
    const RequestRun run = SimulateRequest(/*steps=*/5, /*cancel_at=*/-1);
    CHECK_FALSE(run.cancelled);
    CHECK(run.handle_uses == 5);
    CHECK(run.requester_closed);
    CHECK_FALSE(run.watcher_closed);
}

TEST_CASE("watcher wins the close: the requester skips all handle use") {
    // Cancel observed before the first pre-call check: the transfer never
    // touches the handle and surfaces as cancelled instead.
    const RequestRun run = SimulateRequest(5, 0);
    CHECK(run.cancelled);
    CHECK(run.handle_uses == 0);
    CHECK(run.watcher_closed);
    CHECK_FALSE(run.requester_closed);
}

TEST_CASE("watcher wins mid-transfer: later steps never use the closed handle") {
    // The shape issue #39 reports: the close lands between two of the
    // requester's steps; every remaining call would use the closed (and
    // possibly recycled) value. The guard makes the next pre-call check
    // bail out instead.
    const RequestRun run = SimulateRequest(5, 2);
    CHECK(run.cancelled);
    CHECK(run.handle_uses == 2);
    CHECK(run.watcher_closed);
    CHECK_FALSE(run.requester_closed);
}

TEST_CASE("watcher wins the tail race: the requester must not re-close") {
    // Cancel observed between the last step and the teardown claim.
    const RequestRun run = SimulateRequest(5, 5);
    CHECK(run.handle_uses == 5);
    CHECK(run.watcher_closed);
    CHECK_FALSE(run.requester_closed);
}

TEST_CASE("requester wins: a late watcher sees the closed state and does nothing") {
    // Cancel observed only after the requester's teardown already closed
    // the handle: the late claim fails and no second close happens.
    const RequestRun run = SimulateRequest(5, 6);
    CHECK_FALSE(run.cancelled);
    CHECK(run.handle_uses == 5);
    CHECK(run.requester_closed);
    CHECK_FALSE(run.watcher_closed);
}

TEST_CASE("double cancel: the watcher closes the handle exactly once") {
    CancelGuard guard;
    FakeHandle handle;
    // First poll tick after the token flips: claim, then close.
    REQUIRE(guard.ClaimAbort());
    handle.Close();
    // A second tick (the token stays true) must not claim again, and the
    // requester's teardown claim must not close the already-closed handle.
    CHECK_FALSE(guard.ClaimAbort());
    CHECK_FALSE(guard.ClaimClose());
    CHECK(handle.Closes() == 1);
}

TEST_CASE("the abort flag publishes before the watcher's close completes") {
    CancelGuard guard;
    FakeHandle handle;
    // The (a) ordering of the fix: the claim is published first, the close
    // follows. A requester checking between the two sees the abort, skips
    // the handle, and loses the close claim to the watcher.
    REQUIRE(guard.ClaimAbort());
    CHECK(guard.Aborted());
    CHECK_FALSE(guard.ClaimClose());
    handle.Close();  // the watcher's close, after the requester bailed out
    CHECK(handle.Closed());
    CHECK(handle.Closes() == 1);
    CHECK(handle.Uses() == 0);
}

TEST_CASE("threaded claims: exactly one closer under real interleavings") {
    // Both sides race their claims on real threads with jittered starts,
    // 200 fresh guards in a row; whichever claim wins, the handle is
    // closed exactly once. Runs under the TSan suite too - the guard's
    // atomics must stay race-free.
    for (int round = 0; round < 200; ++round) {
        CancelGuard guard;
        FakeHandle handle;
        std::thread watcher([&guard, &handle, round] {
            std::this_thread::sleep_for(
                std::chrono::microseconds(static_cast<int>(round % 5)));
            if (guard.ClaimAbort()) {
                handle.Close();
            }
            // The double-cancel tick: must never win a second close.
            if (guard.ClaimAbort()) {
                handle.Close();
            }
        });
        std::thread requester([&guard, &handle] {
            if (!guard.Aborted()) {
                handle.Use();
            }
            if (guard.ClaimClose()) {
                handle.Close();
            }
        });
        watcher.join();
        requester.join();
        CHECK(handle.Closes() == 1);
        CHECK(handle.Uses() <= 1);
    }
}
