#include "os/LinuxHotkeyListener.h"

#include "core/Log.h"
#include "os/DataDir.h"
#include "os/LinuxKeysym.h"

#include <X11/XKBlib.h>
#include <X11/Xlib.h>
#include <X11/keysym.h>

#include "os/X11ErrorTrap.h"

#include <poll.h>

#include <fcntl.h>
#include <sys/eventfd.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <mutex>
#include <set>
#include <stdexcept>

// The header pins the X connection poll bits to the POSIX-fixed poll(2)
// values; prove the pin against this platform's <poll.h>.
static_assert(kXPollReadable == POLLIN, "X connection poll bit pin drifted from POLLIN");
static_assert(kXPollError == POLLERR, "X connection poll bit pin drifted from POLLERR");
static_assert(kXPollHangup == POLLHUP, "X connection poll bit pin drifted from POLLHUP");
static_assert(kXPollInvalid == POLLNVAL, "X connection poll bit pin drifted from POLLNVAL");

// P1-1: the header pins the X11 protocol modifier-mask bits (X.h) for the
// portable chord-synthesis seam; prove the pins against the real X11
// headers this file includes.
static_assert(kX11ShiftMask == ShiftMask, "modifier mask pin drifted from ShiftMask");
static_assert(kX11LockMask == LockMask, "modifier mask pin drifted from LockMask");
static_assert(kX11ControlMask == ControlMask,
              "modifier mask pin drifted from ControlMask");
static_assert(kX11Mod1Mask == Mod1Mask, "modifier mask pin drifted from Mod1Mask");
static_assert(kX11Mod2Mask == Mod2Mask, "modifier mask pin drifted from Mod2Mask");
static_assert(kX11Mod4Mask == Mod4Mask, "modifier mask pin drifted from Mod4Mask");

namespace {

using lwf::linuxkeys::KeysymToCoreVk;

struct X11ErrorState {
    // W04-3: atomic so the recorded bits are race-free even if an error ever
    // arrives on a display this listener does not own (it is delegated and
    // never recorded, but the flags stay TSan-clean regardless).
    std::atomic<bool> bad_access{false};  // another client already grabbed the key
    std::atomic<bool> bad_value{false};   // the server rejected the grab request

    void Reset() {
        bad_access.store(false);
        bad_value.store(false);
    }
};

X11ErrorState g_grab_errors;

// W04-3 (post-fix review): XSetErrorHandler is PROCESS-global, not
// per-display, and while the grab burst runs, errors from the OTHER X
// connections (the injector's typing display, the FR-09 probe's per-call
// display - both engine-thread owned) used to be misfiled here as grab
// failures, racing the flags from that thread and logging misleading
// startup/re-grab warnings. The handler now:
//   - records only errors on THIS listener's worker-owned display (errors
//     on that display are dispatched on this worker thread during its own
//     XSync, so the flags have no cross-thread writer left);
//   - swallows only the two grab-request outcomes: BadAccess (the chord is
//     already owned by another client) and BadValue (the server rejected
//     the grab request itself);
//   - delegates everything else through the shared trap guard's chain, so
//     the probe's own recorder (W04-1, os/ActiveWindow.cpp) still sees its
//     errors when the traps overlap.
// FD2 (RV-FD N1/N2/N3): the trap LIFECYCLE (install/restore, previous-handler
// and owner-display bookkeeping) is managed by the shared
// lwf::x11trap::X11ErrorTrap (os/X11ErrorTrap.h): serialized with the
// probe's trap under one process-wide mutex, LIFO-disciplined restore, and
// delegation resolved against the live open-trap registry. A delegated error
// no open trap owns is recorded by the guard (ForeignErrorRecorded) and
// swallowed - NOT handed to Xlib's default handler, which prints and calls
// exit(1). There is no null "previous" to branch on: XSetErrorHandler's
// first return in a process is the DEFAULT handler's pointer (RV-FD,
// live-verified against libX11 1.8.12), so the old null-check branch was
// dead code and this comment's "never exit(1) for another connection's
// transient error" promise did not hold as implemented.
int GrabErrorHandler(Display* display, XErrorEvent* event) {
    const bool grab_related =
        event->error_code == BadAccess || event->error_code == BadValue;
    if (lwf::x11trap::X11ErrorTrap::OwnsDisplay(&GrabErrorHandler, display) && grab_related) {
        if (event->error_code == BadAccess) {
            g_grab_errors.bad_access.store(true);
        } else {
            g_grab_errors.bad_value.store(true);
        }
        return 0;
    }
    return lwf::x11trap::X11ErrorTrap::Delegate(&GrabErrorHandler, display, event);
}

std::int64_t NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

// UP-N2 (learn-mode lockup): the learn-cancel keysym, pinned locally because
// <X11/keysym.h> defines XK_Escape as a MACRO, which would rewrite the
// lwf::linuxkeys::XK_Escape constant's name into gibberish in this TU. The
// static_assert proves the pin against the X11 macro itself.
constexpr std::uint32_t kLearnEscapeKeysym = 0xff1b;  // XK_Escape
static_assert(kLearnEscapeKeysym == XK_Escape, "learn escape keysym pin drifted");

// Issue #85: how long GrabsFor waits for a re-grab the worker was asked
// for. The request wakes the worker (Impl::WakeWorker), so a live worker
// answers within the few round-trips of the re-grab itself; without a
// wake-up fd it answers on its next poll timeout (100 ms), still well
// inside this. A dead worker is caught by the caller's WorkerAlive check,
// and the bound only keeps a stuck worker from holding the daemon thread.
constexpr int kRegrabWaitMs = 1000;

// P0-7 (audit H6): the pre-opened fd for the fatal X I/O marker. The Xlib
// contract says the installed I/O error handler must not return, so it may
// only use async-signal-safe calls: one fixed, pre-rendered line written
// with write(2) to this fd (lwf::Log is not async-safe - it formats, locks
// and opens files), then _exit(kXIoErrorExitCode).
int g_xio_marker_fd = -1;

// P0-7: Xlib calls this from whichever thread loses the X connection (the
// listener worker or the injector's engine thread). It must not return;
// the marked exit replaces Xlib's silent exit(1) so systemd/autostart
// restart the daemon observably (full reconnect with backoff is P2-11).
extern "C" int XFatalIoHandler(Display*) {
    static const char kMarker[] =
        "x-io-error: the X server connection was lost; exiting with code 86 so "
        "the supervisor restarts the daemon (auto-reconnect is P2-11)\n";
    const ssize_t ignored = ::write(g_xio_marker_fd, kMarker, sizeof(kMarker) - 1);
    (void)ignored;
    ::_exit(kXIoErrorExitCode);
    return 0;  // unreachable: Xlib forbids returning from this handler
}

std::once_flag g_xlib_init_once;

// P0-7 + UP-N3: process-wide Xlib setup, run once before this file's first
// Xlib call: XInitThreads (two X connections - this listener and the text
// injector - live in two threads), the fatal I/O handler, and the marker
// fd pre-opened while async-safety is still a non-issue.
void EnsureXlibInit() {
    std::call_once(g_xlib_init_once, [] {
        if (XInitThreads() == 0) {
            lwf::Log::Warning(
                "XInitThreads failed: Xlib has no thread support; X connections "
                "stay single-thread-owned as a fallback");
        }
        (void)XSetIOErrorHandler(&XFatalIoHandler);
        // Same layout RunDaemon uses for lwf.log (main.cpp): the marker
        // lands next to the daemon log so one directory holds the evidence.
        const std::string logs_dir = GetDataDir() + "/logs";
        std::error_code ec;
        std::filesystem::create_directories(logs_dir, ec);
        const std::string marker_path =
            (std::filesystem::path(logs_dir) / "x-io-error.txt").string();
        g_xio_marker_fd = ::open(marker_path.c_str(),
                                 O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
        if (g_xio_marker_fd < 0) {
            lwf::Log::Warning("x11 hotkey: cannot pre-open the X I/O error marker at " +
                              marker_path);
        }
    });
}

}  // namespace

namespace {

using HotkeyGrab = X11KeyGrab;

// P1-2 (audit H2, decision D-6): the daemon-side resolver for the pure
// PlanX11Grabs seam; 0 (no keycode for the keysym on this layout) flows
// through and keeps that chord inactive, exactly like before.
std::vector<HotkeyGrab> ComputeGrabs(Display* display, const std::vector<Binding>& bindings,
                                     bool cancel_armed) {
    return PlanX11Grabs(bindings, cancel_armed, [display](std::uint32_t keysym) {
        return static_cast<std::uint32_t>(XKeysymToKeycode(display, keysym));
    });
}

struct GrabInstallResult {
    std::vector<HotkeyGrab> installed;
    std::vector<std::string> conflicting_bindings;
    bool saw_bad_access = false;
    bool saw_bad_value = false;
    bool foreign_error = false;
};

std::string JoinBindingNames(const std::vector<std::string>& names) {
    std::string joined;
    for (const std::string& name : names) {
        if (!joined.empty()) {
            joined += ", ";
        }
        joined += name.empty() ? "(unnamed binding)" : name;
    }
    return joined;
}

GrabInstallResult InstallGrabs(Display* display, Window root,
                               const std::vector<HotkeyGrab>& candidates) {
    GrabInstallResult result;
    std::vector<bool> installed_mask;
    installed_mask.reserve(candidates.size());

    // FD2 (RV-FD N2): serialize install/restore with any concurrently open
    // probe trap using LIFO discipline, and flush each request separately so
    // asynchronous BadAccess/BadValue errors map to exactly one candidate
    // variant instead of invalidating the entire burst.
    const lwf::x11trap::X11ErrorTrap grab_trap(&GrabErrorHandler, display);
    for (const HotkeyGrab& grab : candidates) {
        g_grab_errors.Reset();
        XGrabKey(display, static_cast<KeyCode>(grab.keycode), grab.modifiers, root, False,
                 GrabModeAsync, GrabModeAsync);
        XSync(display, False);
        const bool bad_access = g_grab_errors.bad_access.load();
        const bool bad_value = g_grab_errors.bad_value.load();
        result.saw_bad_access = result.saw_bad_access || bad_access;
        result.saw_bad_value = result.saw_bad_value || bad_value;
        installed_mask.push_back(!bad_access && !bad_value);
        if ((bad_access || bad_value) &&
            std::find(result.conflicting_bindings.begin(), result.conflicting_bindings.end(),
                      grab.binding) == result.conflicting_bindings.end()) {
            result.conflicting_bindings.push_back(grab.binding);
        }
    }
    // N1: an error no open trap owns was delegated past the whole chain
    // during the grab loop - read before the layer closes.
    result.foreign_error = grab_trap.ForeignErrorRecorded();

    result.installed = FilterSuccessfulX11Grabs(candidates, installed_mask);
    return result;
}

}  // namespace

struct LinuxHotkeyListener::Impl {

    std::mutex state_mutex;  // guards bindings_, tracker_
    std::vector<Binding> bindings;
    HotkeyTracker tracker;

    std::mutex queue_mutex;  // guards events_, learned binding, the published grab state
    std::condition_variable grabs_cv;  // GrabsFor waits on it for a pending re-grab
    std::deque<EngineEvent> events;
    std::string learned_binding;
    bool has_learned = false;

    std::vector<HotkeyGrab> grabs;  // worker-side, owned by the worker thread
    // Issue #85: the variants the last install / re-grab planned, beside the
    // ones it holds, copied under queue_mutex for GrabsFor (the worker owns
    // `grabs` and never reads it under that lock).
    //
    // A re-grab is asynchronous: UpdateBindings and SetCancelArmed only
    // request it (the worker runs it on its next pass, which the request
    // wakes it into - see WakeWorker). A Test Chord started in that gap
    // used to look the NEW chord's label up in the OLD plan and answer "not
    // grabbed". So every request bumps `grabs_wanted` (AFTER the bindings /
    // cancel state it concerns are set, BEFORE the worker is told), the
    // worker publishes the generation it planned for (read AFTER it takes
    // the request and BEFORE it reads the state), and GrabsFor waits until
    // the published generation has caught up - a published generation >=
    // wanted therefore always describes the current bindings.
    std::atomic<std::uint64_t> grabs_wanted{0};
    std::vector<HotkeyGrab> planned_grabs;
    std::vector<HotkeyGrab> published_grabs;
    std::uint64_t grabs_published_generation = 0;  // the generation of the plan above
    bool grabs_published = false;  // the worker published a plan at least once
    void PublishGrabState(const std::vector<HotkeyGrab>& candidates,
                          const std::vector<HotkeyGrab>& installed, std::uint64_t generation) {
        std::lock_guard<std::mutex> lock(queue_mutex);
        planned_grabs = candidates;
        published_grabs = installed;
        grabs_published_generation = generation;
        grabs_published = true;
        grabs_cv.notify_all();
    }
    // Ends the published state (the X connection died, or the worker was
    // stopped): GrabsFor answers "no grab state" instead of a stale plan.
    void RetireGrabState() {
        std::lock_guard<std::mutex> lock(queue_mutex);
        grabs_published = false;
        grabs_cv.notify_all();
    }
    // The requester's half: the state it concerns is already set.
    void RequestRegrab() {
        grabs_wanted.fetch_add(1, std::memory_order_seq_cst);
        regrab_requested.store(true);
        WakeWorker();
    }

    // Issue #85 (optimizer pass): the worker's wake-up fd. Its poll of the X
    // connection sleeps up to 100 ms, and a re-grab request that arrived in
    // between used to wait that timeout out (GrabsFor blocked ~100 ms after
    // every UpdateBindings / SetCancelArmed; measured 100.3 ms p50 on Xvfb).
    // RequestRegrab writes one event, so the poll returns at once and the
    // request runs on the pass that follows; the 100 ms timeout itself
    // stays - it still paces the learn tick and the stuck-key guard when
    // nothing happens. eventfd: one 8-byte counter, no reader can lose a
    // wake (a second write before the worker drains only adds to the
    // counter, and one read takes it all).
    //
    // Ownership: created in Start() before the thread exists and closed in
    // Stop() (and on Start's failure path) after the join, so the worker
    // only ever sees an open fd or -1; only the daemon thread writes to it
    // and only the worker reads from it. -1 when eventfd() failed (EMFILE
    // and the like): the loop then polls the X connection alone and the
    // request waits for the timeout exactly as before.
    int wake_fd = -1;

    void WakeWorker() {
        if (wake_fd < 0) {
            return;
        }
        // EAGAIN (the counter is already at its maximum, 2^64-1) or a
        // write shorter than 8 bytes cannot happen in practice; either way
        // the poll timeout still runs the request.
        const std::uint64_t one = 1;
        const ssize_t ignored = ::write(wake_fd, &one, sizeof(one));
        (void)ignored;
    }

    // The worker's half, after its poll reported the fd readable: takes the
    // counter so the next poll sleeps again. A readable eventfd never blocks
    // a read; the loop only retries an interrupted one.
    void DrainWake() {
        for (;;) {
            std::uint64_t counter = 0;
            const ssize_t got = ::read(wake_fd, &counter, sizeof(counter));
            if (got == static_cast<ssize_t>(sizeof(counter))) {
                return;
            }
            if (got < 0 && errno == EINTR) {
                continue;
            }
            return;  // EAGAIN: the counter is empty - nothing left to take
        }
    }

    void CloseWakeFd() {
        if (wake_fd >= 0) {
            ::close(wake_fd);
            wake_fd = -1;
        }
    }

    std::atomic<bool> stop{false};
    std::atomic<bool> hook_installed{false};
    // IB-81 (round 4): the one cross-thread learn state (LearnPhaseState):
    // requested by the daemon thread (BeginLearnMode), taken to Active by
    // the worker BEFORE it grabs the keyboard, back to Idle once the
    // session's exit is complete. The daemon reads it through LearnBusy()
    // and ends its learn session on the first pass that finds it Idle.
    LearnPhaseState learn_phase;
    std::atomic<bool> regrab_requested{false};
    std::atomic<bool> worker_running{false};
    // Issue #81: set once the worker's X connection is open, cleared on
    // every RunLoop exit (ScopedWorkerAlive) - the liveness signal learn
    // mode is gated on. hook_installed only says a chord is grabbed.
    std::atomic<bool> worker_alive{false};

    // REV-2 (P1-1 follow-up): set by UpdateBindings right before it requests
    // the re-grab. SetBindings (the tracker-side half of UpdateBindings)
    // clears every chord's state, so the worker-side synthesis mask is stale
    // chord knowledge: the re-grab path consumes this bit and drops it, so
    // the next event re-synthesizes every participant its state shows.
    // Stored BEFORE regrab_requested so the worker never consumes a re-grab
    // without seeing this bit set for the same swap.
    std::atomic<bool> bindings_swapped{false};

    // P1-2 (audit H2, decision D-6): armed state of the cancel key. The
    // engine arms it exactly while a cancel is actionable (recording);
    // a change requests a re-grab so the cancel key is held by us only
    // while armed and stays free for the user while idle.
    std::atomic<bool> cancel_armed{false};

    // Startup handshake: the worker owns the Xlib Display end to end (Xlib
    // Displays are thread-bound), and Start() blocks until the worker has
    // either installed the grabs or collected a fatal error.
    std::mutex start_mutex;
    std::condition_variable start_cv;
    bool startup_done = false;
    std::string start_error;

    // Worker-side state (IB-81 round 4: worker-private - the daemon thread
    // reads learn_phase through LearnBusy(), never this): the keyboard grab
    // of the learn session is held. Set once the phase is Active and before
    // the grab; cleared on every session exit BEFORE the phase goes Idle,
    // so the chord, if any, is published and the keyboard released first.
    // Events are routed to the learn path and the loop tick runs on this
    // flag, not on the phase: a Requested phase does not say whether the
    // grab is held (a first request: no; a restart request during a live
    // session: yes), and a tick against a stale deadline would cancel the
    // waiting request.
    bool learn_active = false;
    // UP-N2 (learn-mode lockup): the absolute steady-clock deadline of the
    // active learn session (set when the keyboard grab succeeds); the loop
    // and the event path feed it to EvaluateLearnEvent so an abandoned
    // session auto-cancels even when nothing is pressed at all.
    std::int64_t learn_deadline_ms = 0;

    // IB-81: the lone-modifier candidate of the active learn session
    // (worker-side, like learn_active). A modifier press only starts a
    // candidate; the loop tick captures it once it has been held alone for
    // kModifierOnlyHoldMs, or the next event captures the chord instead.
    LearnModifierTracker learn;

    // P1-1 (audit H1, +UP-N1/N16): worker-side chord synthesis state. X11
    // delivers only the grabbed key's events; this machine reconstructs the
    // other chord participants from the state-mask delta between events.
    X11ModifierStateTracker synthesis;

    // (W04-4 removed the worker-side repeat filter members: the fallback
    // that applied them dropped the REAL release after a repeat streak;
    // HandlePendingEvents now honors every release - see the event path.)

    Display* display = nullptr;  // worker-owned after Start()
    Window root = 0;
    std::thread worker;
};

LinuxHotkeyListener::LinuxHotkeyListener(std::vector<Binding> bindings,
                                         HotkeyTracker::Options options)
    : impl_(new Impl) {
    impl_->bindings = std::move(bindings);
    impl_->tracker.SetOptions(options);
}

LinuxHotkeyListener::~LinuxHotkeyListener() {
    Stop();
}

bool LinuxHotkeyListener::DisplayAvailable() {
    EnsureXlibInit();  // P0-7: threads + fatal I/O handler before any Xlib call
    Display* display = XOpenDisplay(nullptr);
    if (display == nullptr) {
        return false;
    }
    XCloseDisplay(display);
    return true;
}

void LinuxHotkeyListener::Start() {
    EnsureXlibInit();  // P0-7: threads + fatal I/O handler before any Xlib call
    if (impl_->worker_running.load()) {
        return;  // already running
    }

    {
        std::lock_guard<std::mutex> lock(impl_->state_mutex);
        impl_->tracker.SetBindings(impl_->bindings);
    }

    impl_->stop.store(false);
    {
        std::lock_guard<std::mutex> lock(impl_->start_mutex);
        impl_->startup_done = false;
        impl_->start_error.clear();
    }
    // Before the thread exists, so a request that sees worker_running can
    // always wake it (Impl::wake_fd).
    impl_->CloseWakeFd();
    impl_->wake_fd = ::eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (impl_->wake_fd < 0) {
        lwf::Log::Warning("x11 hotkey: cannot create the worker wake-up fd (errno " +
                          std::to_string(errno) +
                          "); re-grabs wait for the worker's poll timeout instead");
    }
    impl_->worker = std::thread([this] { RunLoop(); });

    // Fail fast on the worker's behalf: display unreachable or a chord
    // already owned by another application both surface as exceptions from
    // Start, exactly like the Windows hook adapter. R28-1: the flags are
    // cleared HERE after the join - RunLoop no longer clears them itself,
    // so the flag can never say "not running" while the thread object is
    // still joinable.
    std::unique_lock<std::mutex> lock(impl_->start_mutex);
    impl_->start_cv.wait(lock, [this] { return impl_->startup_done; });
    if (!impl_->start_error.empty()) {
        lock.unlock();
        if (impl_->worker.joinable()) {
            impl_->worker.join();
        }
        impl_->worker_running.store(false);
        impl_->CloseWakeFd();
        throw std::runtime_error(impl_->start_error);
    }
}

void LinuxHotkeyListener::Stop() {
    // R28-1: no early-return guard. RunLoop exits on its own when the X
    // connection dies; it used to clear worker_running on the way out, so
    // the old "not running -> nothing to join" guard skipped the join and
    // the joinable std::thread member hit std::terminate in ~thread at
    // daemon shutdown. Join whenever the thread object is joinable
    // (StopShouldJoinWorker pins that policy); worker_running is cleared
    // HERE, after the join, so it never claims "not running" while the
    // member is still joinable.
    impl_->stop.store(true);
    if (StopShouldJoinWorker(impl_->worker_running.load(), impl_->worker.joinable())) {
        impl_->worker.join();
    }
    impl_->worker_running.store(false);
    impl_->hook_installed.store(false);
    impl_->CloseWakeFd();  // after the join: the worker is done reading it
    impl_->RetireGrabState();  // the worker's plan is gone with its connection
}

bool LinuxHotkeyListener::PollEvent(EngineEvent& out) {
    std::lock_guard<std::mutex> lock(impl_->queue_mutex);
    if (impl_->events.empty()) {
        return false;
    }
    out = impl_->events.front();
    impl_->events.pop_front();
    return true;
}

void LinuxHotkeyListener::SetCancelArmed(bool armed) {
    {
        std::lock_guard<std::mutex> lock(impl_->state_mutex);
        impl_->tracker.SetCancelArmed(armed);
    }
    // P1-2 (audit H2, decision D-6): re-grab on state changes only (the
    // daemon calls this every loop pass with the same value); the worker
    // re-grabs excluding the cancel binding while idle so Escape (default)
    // stays free for the user and other applications.
    if (impl_->cancel_armed.exchange(armed) != armed && impl_->worker_running.load()) {
        impl_->RequestRegrab();
    }
}

void LinuxHotkeyListener::UpdateBindings(std::vector<Binding> bindings) {
    {
        std::lock_guard<std::mutex> lock(impl_->state_mutex);
        impl_->bindings = std::move(bindings);
        impl_->tracker.SetBindings(impl_->bindings);
    }
    if (impl_->worker_running.load()) {
        // The Xlib Display is worker-owned; the worker re-grabs on its next
        // loop pass.
        // REV-2: SetBindings above also cleared every chord's tracker state,
        // so the synthesis previous-state mask must be dropped too (the
        // worker owns it). Stored before the re-grab request so the worker
        // never handles that re-grab without the swap flag.
        impl_->bindings_swapped.store(true);
        impl_->RequestRegrab();
    }
}

void LinuxHotkeyListener::SetTrackerOptions(const HotkeyTracker::Options& options) {
    std::lock_guard<std::mutex> lock(impl_->state_mutex);
    impl_->tracker.SetOptions(options);
}

void LinuxHotkeyListener::BeginLearnMode() {
    impl_->learn_phase.Request();
}

bool LinuxHotkeyListener::TryTakeLearnedBinding(std::string& out) {
    std::lock_guard<std::mutex> lock(impl_->queue_mutex);
    if (!impl_->has_learned) {
        return false;
    }
    impl_->has_learned = false;
    out = impl_->learned_binding;
    return true;
}

bool LinuxHotkeyListener::HookInstalled() const {
    return impl_ != nullptr && impl_->hook_installed.load();
}

bool LinuxHotkeyListener::WorkerAlive() const {
    return impl_ != nullptr && impl_->worker_alive.load();
}

bool LinuxHotkeyListener::LearnBusy() const {
    return impl_ != nullptr && impl_->learn_phase.Busy();
}

bool LinuxHotkeyListener::GrabsFor(const std::string& binding_name,
                                   std::vector<X11KeyGrab>& planned,
                                   std::vector<X11KeyGrab>& installed) const {
    planned.clear();
    installed.clear();
    if (impl_ == nullptr) {
        return false;
    }
    std::unique_lock<std::mutex> lock(impl_->queue_mutex);
    // Wait for a re-grab the worker was asked for but has not run yet, so
    // the answer describes the current bindings (see Impl). Bounded: a
    // worker that cannot run it must not hold the daemon thread, and the
    // stale plan is then the best answer there is.
    impl_->grabs_cv.wait_for(lock, std::chrono::milliseconds(kRegrabWaitMs), [this] {
        return !impl_->grabs_published ||
               impl_->grabs_published_generation >= impl_->grabs_wanted.load();
    });
    if (!impl_->grabs_published) {
        return false;
    }
    for (const HotkeyGrab& grab : impl_->planned_grabs) {
        if (grab.binding == binding_name) {
            planned.push_back(grab);
        }
    }
    installed = impl_->published_grabs;
    return true;
}

void LinuxHotkeyListener::RunLoop() {
    impl_->worker_running.store(true);
    // P1-1: fresh connection, fresh synthesis state (a restart after Stop()
    // must not inherit a stale previous-state mask).
    impl_->synthesis.OnChordReset();
    // IB-81: likewise a fresh learn state. A Stop() during a learn session
    // leaves learn_active and its candidate set on the Impl; a restart would
    // otherwise resume in learn mode on a keyboard it never grabbed, with a
    // candidate that could capture on its first tick. The phase ends with
    // it (a stale Active would keep the daemon's session waiting); a
    // request still waiting for a worker is kept for this fresh one.
    impl_->learn_active = false;
    impl_->learn_phase.End();
    impl_->learn.Reset();

    Display* display = XOpenDisplay(nullptr);
    if (display == nullptr) {
        {
            std::lock_guard<std::mutex> lock(impl_->start_mutex);
            impl_->start_error =
                "cannot open X display (DISPLAY not set or X server unreachable)";
            impl_->startup_done = true;
        }
        impl_->start_cv.notify_all();
        // worker_running stays true: Start's failure path joins this thread
        // and clears the flag (R28-1), so the flag is never "not running"
        // while the thread object is still joinable.
        return;
    }
    impl_->display = display;
    impl_->root = DefaultRootWindow(display);
    // Issue #81: the worker is alive from here until this loop exits, on
    // every exit path (a failed grab burst, a lost connection, Stop()).
    const struct ScopedWorkerAlive {
        std::atomic<bool>& flag;
        explicit ScopedWorkerAlive(std::atomic<bool>& f) : flag(f) { flag.store(true); }
        ~ScopedWorkerAlive() { flag.store(false); }
    } worker_alive(impl_->worker_alive);

    // P0-3 (audit C2): ask the server to stop synthesizing fake
    // KeyRelease/KeyPress pairs while a grabbed key is held, so a hold ends
    // only on the real release. Check and log the return: False means the
    // server has no detectable auto-repeat. W04-4 (post-fix review): there
    // is no release filter anymore - the 50ms heuristic dropped the REAL
    // release after a repeat streak (every repeat press refreshed the
    // window) and hung hold-to-talk on the recording cap. On such servers
    // every release is honored as real (HandlePendingEvents): the residual
    // is an early-ended dictation, never a stuck one.
    if (XkbSetDetectableAutoRepeat(display, True, nullptr) == True) {
        lwf::Log::Info("x11 hotkey: detectable auto-repeat enabled (held keys emit no "
                       "synthetic releases)");
    } else {
        lwf::Log::Warning("x11 hotkey: server has no detectable auto-repeat; "
                          "releases are always honored (a synthetic repeat release "
                          "may end a hold early; the user re-holds)");
    }

    // Grab phase: a non-fatal error handler records BadAccess (key owned by
    // another client — the documented fail-fast case) and bad values
    // (keysym without keycode on this layout — chord stays inactive).
    // P1-2 (audit H2, D-6): the cancel binding is excluded while idle
    // (cancel_armed starts false; the engine arms it when recording).
    // W04-3: the trap is installed for the XGrabKey burst only and the
    // previous handler is restored right after the XSync flush, so no
    // error from later calls (or other connections' traps) can be
    // swallowed by GrabErrorHandler outside this window.
    // FD2 (RV-FD N2): the trap layer's RAII scope serializes install and
    // restore with the probe's trap and restores with LIFO discipline (a
    // probe layer open above this one survives this burst's restore
    // untouched, and this layer's restore cannot be overthrown by one);
    // the restore also runs on exception unwind, closing the ComputeGrabs
    // bad_alloc gap between install and restore the review noted.
    const std::vector<HotkeyGrab> candidate_grabs =
        ComputeGrabs(display, impl_->bindings, impl_->cancel_armed.load());
    const GrabInstallResult install = InstallGrabs(display, impl_->root, candidate_grabs);
    if (install.foreign_error) {
        lwf::Log::Warning("x11 hotkey: an error arrived on another X connection during the "
                          "grab burst (recorded by the shared error trap; no trap owns that "
                          "connection); ignoring it");
    }
    if (!install.conflicting_bindings.empty()) {
        lwf::Log::Warning(
            "x11 hotkey: skipped conflicting grab variants for " +
            JoinBindingNames(install.conflicting_bindings) +
            "; retaining every successfully installed variant" +
            (install.saw_bad_access ? " (another client owns one or more grabs)" : "") +
            (install.saw_bad_value ? " (the X server rejected one or more keycodes)" : ""));
    }
    if (!candidate_grabs.empty() && install.installed.empty()) {
        {
            std::lock_guard<std::mutex> lock(impl_->start_mutex);
            impl_->start_error = install.saw_bad_access
                ? "all configured X11 hotkey grabs conflict with another application"
                : "the X server rejected all configured hotkey grab requests";
            impl_->startup_done = true;
        }
        impl_->start_cv.notify_all();
        XCloseDisplay(display);
        impl_->display = nullptr;
        // worker_running stays true: Start's failure path joins this
        // thread and clears the flag (R28-1).
        return;
    }
    impl_->hook_installed.store(!install.installed.empty());
    impl_->grabs = install.installed;
    impl_->PublishGrabState(candidate_grabs, install.installed, impl_->grabs_wanted.load());
    lwf::Log::Info("x11 hotkey: " + std::to_string(impl_->grabs.size()) +
                   " grab variants installed");
    {
        std::lock_guard<std::mutex> lock(impl_->start_mutex);
        impl_->startup_done = true;
    }
    impl_->start_cv.notify_all();

    const int fd = XConnectionNumber(display);
    bool connection_lost = false;
    while (!impl_->stop.load()) {
        if (impl_->regrab_requested.exchange(false)) {
            // Issue #85: the generation is read after the request is taken
            // and before the state is read, so publishing it says "this
            // plan was computed from the bindings and cancel state as of
            // every request made before now" (see Impl::grabs_wanted).
            const std::uint64_t regrab_generation = impl_->grabs_wanted.load();
            // REV-2 (P1-1 follow-up): UpdateBindings swapped the bindings and
            // SetBindings cleared every chord's tracker state with it - the
            // synthesis previous-state mask is stale chord knowledge, so it
            // must be dropped here or the first events after a SIGHUP reload
            // / TUI save would synthesize against pre-swap modifier state
            // (the same never-matches-again failure as a completed chord).
            if (impl_->bindings_swapped.exchange(false)) {
                impl_->synthesis.OnChordReset();
            }
            std::vector<HotkeyGrab> fresh_grabs;
            {
                std::lock_guard<std::mutex> lock(impl_->state_mutex);
                fresh_grabs = ComputeGrabs(display, impl_->bindings, impl_->cancel_armed.load());
            }
            for (const HotkeyGrab& grab : impl_->grabs) {
                XUngrabKey(display, static_cast<KeyCode>(grab.keycode), grab.modifiers, impl_->root);
            }
            const GrabInstallResult regrab = InstallGrabs(display, impl_->root, fresh_grabs);
            impl_->grabs = regrab.installed;
            impl_->PublishGrabState(fresh_grabs, regrab.installed, regrab_generation);
            impl_->hook_installed.store(!impl_->grabs.empty());
            if (regrab.foreign_error) {
                lwf::Log::Warning("x11 hotkey: an error arrived on another X connection during "
                                  "the re-grab (recorded by the shared error trap; no trap "
                                  "owns that connection); ignoring it");
            }
            if (!regrab.conflicting_bindings.empty()) {
                const std::string message =
                    "x11 hotkey: re-grab skipped conflicting variants for " +
                    JoinBindingNames(regrab.conflicting_bindings) +
                    (regrab.saw_bad_access ? " (another client owns one or more grabs)" : "") +
                    (regrab.saw_bad_value ? " (the X server rejected one or more keycodes)" : "") +
                    (impl_->grabs.empty() ? "; no X11 hotkey grabs remain active"
                                          : "; remaining hotkeys stay active");
                if (impl_->grabs.empty()) {
                    lwf::Log::Error(message);
                } else {
                    lwf::Log::Warning(message);
                }
            }
        }

        // IB-81 (round 4): the phase becomes Active BEFORE the grab, so a
        // daemon pass inside the XGrabKeyboard round-trip finds the
        // listener busy. The daemon ends its learn session on the first
        // pass that finds it Idle, and the two flags this replaces were
        // both false while this thread sat in that round-trip: 10/10
        // spurious `ended` for a session that then ran to its own exits
        // while the TUI had already reported it over.
        if (impl_->learn_phase.Begin()) {
            impl_->learn_active = true;
            const int grab_result =
                XGrabKeyboard(display, impl_->root, False, GrabModeAsync, GrabModeAsync,
                              CurrentTime);
            if (grab_result == GrabSuccess) {
                // IB-81: a fresh session starts with no lone-modifier
                // candidate (a leftover from an earlier session would
                // capture on the first tick).
                impl_->learn.Reset();
                // UP-N2 (learn-mode lockup): the deadline auto-cancels a
                // session the user abandoned, and the hint makes the Escape
                // exit discoverable instead of a surprise capture.
                impl_->learn_deadline_ms = NowMs() + kLearnModeTimeoutMs;
                // IB-81: the hold is rendered from the constant so the hint
                // cannot drift from kModifierOnlyHoldMs.
                lwf::Log::Info("learn mode: press the new hotkey, or hold a modifier alone "
                               "for " +
                               std::to_string(kModifierOnlyHoldMs) +
                               " ms to bind it by itself (Escape cancels; auto-cancels "
                               "after 10 s)");
            } else {
                // No session: the grab flag and the phase go back together,
                // so the tick below never runs against a stale deadline. A
                // request that arrived during the refused grab stays
                // Requested (End fails) and the grab is retried next pass.
                impl_->learn_active = false;
                impl_->learn_phase.End();
                lwf::Log::Warning("learn mode: could not grab the keyboard");
            }
        }

        // UP-N2 (learn-mode lockup): a hesitant user pressing nothing must
        // not keep the whole keyboard swallowed forever. IB-81: the same
        // pass is the learn tick - the poll below sleeps at most 100 ms,
        // so the deadline is honored within ~100 ms and a lone modifier is
        // captured within ~100 ms of its hold window elapsing; feeding the
        // same state machine the event path uses keeps one decision table
        // (the timeout wins over a capture).
        if (impl_->learn_active) {
            const LearnExit tick = impl_->learn.OnTick(NowMs(), impl_->learn_deadline_ms);
            if (tick == LearnExit::Cancel) {
                CancelLearnMode(display, "learn mode: timed out after 10 s; cancelled");
            } else if (tick == LearnExit::Capture) {
                // Modifier-only capture: no event carries the held keys, the
                // candidate does.
                CaptureLearnedBinding(display, impl_->learn.HeldModifierVks());
            }
        }

        // Poll the X socket with a timeout so stop/regrab/learn flags are
        // honored even when no keys are pressed. The worker's wake-up fd
        // (Impl::wake_fd) joins the set: a re-grab request ends the wait at
        // once, and the drained counter lets the next poll sleep again.
        struct pollfd pfds[2] = {};
        pfds[0].fd = fd;
        pfds[0].events = POLLIN;
        pfds[1].fd = impl_->wake_fd;
        pfds[1].events = POLLIN;
        const int ready = ::poll(pfds, impl_->wake_fd >= 0 ? 2 : 1, 100);
        if (impl_->wake_fd >= 0 && (pfds[1].revents & POLLIN) != 0) {
            impl_->DrainWake();
        }
        if (ready > 0) {
            // P0-7 (audit H6): POLLERR/POLLHUP on the X connection is fatal
            // but logged - break out cleanly instead of spinning on the dead
            // fd. The cleanup below hits Xlib's fatal I/O path, which the
            // installed handler turns into the marker + observable exit;
            // in-process reconnect with backoff is P2-11.
            const XConnectionPollStatus poll_status = ClassifyXConnectionPoll(pfds[0].revents);
            if (poll_status == XConnectionPollStatus::EventsReady) {
                HandlePendingEvents(display);
            } else if (poll_status == XConnectionPollStatus::ConnectionLost) {
                lwf::Log::Error(
                    "x11 hotkey: X connection lost (poll reported "
                    "POLLERR/POLLHUP/POLLNVAL); stopping the hotkey listener "
                    "(auto-reconnect is P2-11)");
                impl_->hook_installed.store(false);
                impl_->RetireGrabState();  // no stale plan answers GrabsFor
                connection_lost = true;
            }
        }
        if (connection_lost) {
            break;
        }

        std::vector<EngineEvent> ticked;
        bool tick_chord_reset = false;
        {
            std::lock_guard<std::mutex> lock(impl_->state_mutex);
            const TrackerResult tick_result = impl_->tracker.Tick(NowMs());
            ticked = tick_result.events;
            tick_chord_reset = tick_result.chord_reset;
        }
        PushEvents(ticked);
        // P1-1 + REV-2: the stuck-chord force release resets the tracker's
        // chord knowledge for EVERY role (fully-matched PTT chords emit
        // PttRelease; incomplete and non-PTT chords reset silently), so the
        // synthesis must forget its previous-state mask in all those cases.
        if (tick_chord_reset) {
            impl_->synthesis.OnChordReset();
        }
    }

    // Release the keyboard (learn mode may hold it) and every grab.
    XUngrabKeyboard(display, CurrentTime);
    for (const HotkeyGrab& grab : impl_->grabs) {
        XUngrabKey(display, static_cast<KeyCode>(grab.keycode), grab.modifiers, impl_->root);
    }
    XSync(display, False);
    XCloseDisplay(display);
    impl_->display = nullptr;
    // R28-1: worker_running is deliberately left TRUE here - whether this
    // exit came from Stop() (which clears the flag after joining us) or
    // from a lost X connection (the thread object stays joinable until
    // Stop joins it), the flag must never claim "not running" while the
    // member is still joinable. A restart therefore goes through Stop()
    // first, and ~LinuxHotkeyListener's Stop() join prevents the ~thread
    // std::terminate.
}

void LinuxHotkeyListener::HandlePendingEvents(void* display_ptr) {
    Display* display = static_cast<Display*>(display_ptr);
    while (XPending(display) > 0) {
        XEvent event{};
        XNextEvent(display, &event);
        if (event.type == MappingNotify) {
            // Keyboard layouts may change while the daemon is running
            // (setxkbmap, desktop settings, hot-plug). Refresh Xlib's
            // keycode/keysym cache, then reuse the worker-owned re-grab path
            // so every configured binding is resolved against the new map.
            XRefreshKeyboardMapping(&event.xmapping);
            impl_->regrab_requested.store(true);
            lwf::Log::Info("x11 hotkey: keyboard mapping changed; refreshing grabs");
            continue;
        }
        if (event.type != KeyPress && event.type != KeyRelease) {
            continue;
        }
        const std::uint32_t keysym =
            static_cast<std::uint32_t>(XLookupKeysym(&event.xkey, 0));
        const std::uint32_t vk = KeysymToCoreVk(keysym);

        if (impl_->learn_active) {
            HandleLearnEvent(display, &event, keysym);
            continue;
        }
        // W04-4 (post-fix review): every KeyRelease is honored as the real
        // one. The old no-detectable-autorepeat fallback dropped releases
        // arriving <50ms after the same keycode's last press, but each
        // repeat press refreshed that window - after a key was held through
        // one repeat interval the FINAL genuine release was dropped too,
        // and hold-to-talk recorded to the 30s cap / the 35s stuck-key
        // guard on exactly the servers the fallback existed for. A
        // synthetic early release now just ends that dictation early (the
        // user re-holds); a dropped release could hang the capture.
        // P0-3 remains the primary fix: XkbSetDetectableAutoRepeat above
        // makes fake releases never happen at all on every stock server.

        // P1-1 (audit H1, +UP-N1/N16): X11 delivered only this key's events;
        // synthesize the other chord participants from the state-mask delta
        // (downs before the key so the chord is complete at its press, ups
        // for modifiers that went away) and feed the whole sequence to the
        // tracker so chords finally match - including the code-default
        // Ctrl+Win PTT binding.
        const std::vector<RawKeyEvent> sequence =
            impl_->synthesis.OnKeyEvent(event.xkey.state, vk, event.type == KeyPress,
                                        NowMs());
        for (const RawKeyEvent& raw : sequence) {
            TrackerResult result;
            {
                std::lock_guard<std::mutex> lock(impl_->state_mutex);
                result = impl_->tracker.Feed(raw);
            }
            PushEvents(result.events);
            // P1-1 + REV-2: the tracker reset a chord (any role's completed
            // chord or a drained incomplete one - PttRelease is only the
            // PushToTalk-visible case), so the chord's key state was
            // forgotten and the next event must re-synthesize every
            // participant its state shows (without this, only repeated PTT
            // cycles worked; non-PTT chords fired once, then never again).
            if (result.chord_reset) {
                impl_->synthesis.OnChordReset();
            }
        }
    }
}

void LinuxHotkeyListener::HandleLearnEvent(void* display_ptr, const void* event_ptr,
                                           std::uint32_t keysym) {
    Display* display = static_cast<Display*>(display_ptr);
    const XEvent& event = *static_cast<const XEvent*>(event_ptr);
    // UP-N2 (learn-mode lockup): the pure decision table decides whether
    // this event captures, cancels (Escape) or keeps learning; the timeout
    // also cancels through the loop-side deadline check when nothing is
    // pressed at all. Before this, the ONLY exit was a non-modifier
    // KeyPress - so Escape was captured as the new binding and a hesitant
    // user had every keystroke swallowed system-wide with no way out.
    // IB-81: the decision runs through the learn state machine, which also
    // carries the lone-modifier candidate between events (a modifier press
    // starts it, a modifier held alone for kModifierOnlyHoldMs captures).
    const bool is_escape = keysym == kLearnEscapeKeysym;
    // IB-81: the event's own state mask goes in with the key - a modifier
    // release still reports every held modifier, which is how the tracker
    // keeps the still-held keys of a partially released chord.
    const LearnExit decision = impl_->learn.OnEvent(
        event.type == KeyPress, lwf::linuxkeys::IsModifierKeysym(keysym), is_escape, keysym,
        event.xkey.state, NowMs(), impl_->learn_deadline_ms);
    if (decision == LearnExit::Ignore) {
        return;  // releases and modifier-only presses do not finish learning
    }
    if (decision == LearnExit::Cancel) {
        CancelLearnMode(display, is_escape ? "learn mode: cancelled by Escape"
                                           : "learn mode: timed out after 10 s; cancelled");
        return;
    }
    if (impl_->learn.ModifierOnlyPending()) {
        // IB-81: the modifiers held alone past the hold window are the chord.
        CaptureLearnedBinding(display, impl_->learn.HeldModifierVks());
        return;
    }
    std::set<std::uint32_t> pressed;
    AddStateModifiers(event.xkey.state, pressed);
    std::vector<std::uint32_t> keys(pressed.begin(), pressed.end());
    const std::uint32_t vk = KeysymToCoreVk(keysym);
    if (vk != 0) {
        keys.push_back(vk);
    }
    CaptureLearnedBinding(display, std::move(keys));
}

// IB-81: the capture exit of learn mode for both capture kinds - the chord
// that ends on the event's key, and the lone modifiers held past
// kModifierOnlyHoldMs (whose keys the candidate carries, since no event
// reports them). The learned binding is published exactly as before.
void LinuxHotkeyListener::CaptureLearnedBinding(void* display_ptr,
                                                std::vector<std::uint32_t> keys) {
    Display* display = static_cast<Display*>(display_ptr);
    XUngrabKeyboard(display, CurrentTime);
    // Same flush as the cancel path below (UP-N2): Xlib does not flush a
    // request that needs no reply, so without the XSync the ungrab sits in
    // the output buffer until the next event forces a flush. A
    // modifier-only capture happens while the modifier is still HELD, so
    // its repeat presses and its release would still be routed to the
    // learn-mode grab and reach the normal event path as phantom presses of
    // the key that was just bound. XSync flushes AND confirms, so the
    // keyboard is really back when this returns.
    XSync(display, False);
    // P1-1: learn mode consumed the whole keyboard; the state masks of the
    // events it swallowed were never observed, so the synthesis must
    // re-derive every modifier from the next event's state.
    impl_->synthesis.OnChordReset();
    impl_->learn.Reset();

    Binding binding;
    binding.role = BindingRole::PushToTalk;
    binding.keys = std::move(keys);
    binding.label = HotkeyBinding::Serialize(binding);
    {
        std::lock_guard<std::mutex> lock(impl_->queue_mutex);
        impl_->learned_binding = binding.label;
        impl_->has_learned = true;
    }
    // Last: the chord is published and the keyboard released before the
    // phase goes Idle, so a daemon pass that samples "not busy" first finds
    // the chord in the take that follows (Impl).
    impl_->learn_active = false;
    impl_->learn_phase.End();
    lwf::Log::Info("learn mode: captured " + binding.label);
}

// UP-N2 (learn-mode lockup): the cancel exit of learn mode. Releasing the
// active keyboard grab IS "restore the normal grabs": the passive XGrabKey
// chord grabs stay installed the whole time (an active keyboard grab merely
// shadows them), so they take effect again the moment the grab is released.
// The synthesis reset mirrors the capture path: learn mode swallowed every
// keystroke, so the previous-state mask is stale either way. A toast for the
// timeout is deliberately NOT attempted here: LinuxNotifier::Notify blocks
// on the notify-send child (the runner enforces a wall-clock timeout of up
// to 5 s) and this worker is the thread that must release the keyboard -
// the toast is recorded as follow-up for the engine/bridge layer, which owns
// the notifier.
void LinuxHotkeyListener::CancelLearnMode(void* display_ptr, const char* log_line) {
    Display* display = static_cast<Display*>(display_ptr);
    XUngrabKeyboard(display, CurrentTime);
    // UP-N2: Xlib does not flush a request that needs no reply, and the
    // poll(2) below waits for input only - without this XSync the ungrab
    // sits in the output buffer until the next event forces a flush, and
    // the FIRST keystroke after the timeout cancel is still routed to the
    // learn-mode grab (probe-verified: it fed the tracker a phantom
    // modifier-down whose release escaped to the root, and the next chord
    // hold synthesized a spurious double-tap Toggle). XSync flushes AND
    // confirms, so the keyboard is really back when this returns.
    XSync(display, False);
    impl_->synthesis.OnChordReset();
    impl_->learn.Reset();  // IB-81: a cancelled session leaves no candidate behind
    // Last: the keyboard is back before the phase goes Idle (Impl).
    impl_->learn_active = false;
    impl_->learn_phase.End();
    lwf::Log::Info(log_line);
}

void LinuxHotkeyListener::PushEvents(const std::vector<EngineEvent>& events) {
    if (events.empty()) {
        return;
    }
    std::lock_guard<std::mutex> lock(impl_->queue_mutex);
    for (const EngineEvent& event : events) {
        impl_->events.push_back(event);
        if (impl_->events.size() > 64) {
            impl_->events.pop_front();
        }
    }
}
