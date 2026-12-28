#include "os/X11SelectionOwner.h"

#include "core/Log.h"
#include "os/X11ErrorTrap.h"
#include "os/X11SelectionPolicy.h"

#include <X11/Xatom.h>
#include <X11/Xlib.h>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <poll.h>
#include <string>
#include <thread>
#include <vector>

namespace {

// How long the event thread waits for input before re-checking the stop flag.
constexpr int kPollTimeoutMs = 50;
// Bound on the server-timestamp round trip during Own().
constexpr int kTimestampWaitMs = 500;

// Set from the trap handler for this owner's connection: the serial of the
// most recent request that failed, 0 when none has. One owner is alive at a
// time (see the header), so one value serves the live owner. Own() clears it
// before its first request and reads it after the XSync; ServeRequest
// compares it with the serial range of its own property write, so a late
// error of an earlier request is never mistaken for that write's.
std::atomic<unsigned long> g_owner_error_serial{0};

// Xlib reports request errors through the PROCESS-WIDE error handler, and
// the default handler prints and exits. The common one here is BadWindow: a
// requestor that died between asking for the selection and being answered.
// Record and continue for this owner's connection; everything else goes down
// the shared trap chain (os/X11ErrorTrap.h) like the probe and the grab.
int OwnerErrorHandler(Display* display, XErrorEvent* event) {
    if (lwf::x11trap::X11ErrorTrap::OwnsDisplay(&OwnerErrorHandler, display)) {
        g_owner_error_serial.store(event->serial);
        return 0;
    }
    return lwf::x11trap::X11ErrorTrap::Delegate(&OwnerErrorHandler, display, event);
}

std::int64_t SteadyToNs(std::chrono::steady_clock::time_point when) {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(when.time_since_epoch())
        .count();
}

std::chrono::steady_clock::time_point SteadyFromNs(std::int64_t ns) {
    return std::chrono::steady_clock::time_point(std::chrono::steady_clock::duration(ns));
}

// Predicate for the property round trip that yields a server timestamp.
Bool IsOwnPropertyNotify(Display*, XEvent* event, XPointer window_ptr) {
    const Window window = *reinterpret_cast<Window*>(window_ptr);
    return event->type == PropertyNotify && event->xproperty.window == window ? True : False;
}

}  // namespace

struct X11SelectionOwner::Impl {
    Display* display = nullptr;
    Window window = None;
    // Installed for the connection's whole lifetime (the event thread's
    // replies can fail on a dead requestor at any time); closed in Release()
    // after the event thread has stopped and before the connection closes.
    std::unique_ptr<lwf::x11trap::X11ErrorTrap> trap;
    std::thread event_thread;
    std::mutex release_mutex;  // serializes Release() from any thread

    Atom clipboard = None;
    Atom targets_atom = None;
    Atom timestamp_atom = None;
    std::vector<Atom> offered_atoms;  // OfferedTargets(), interned in order
    Time owned_since = 0;             // ICCCM TIMESTAMP answer

    std::string text;  // written by Own() before the event thread starts

    std::atomic<bool> stop{false};
    // Requests served while the flag is down arrive inside the watcher grace
    // window (see Own()) and are never the paste.
    std::atomic<bool> counting{false};
    std::atomic<bool> held{false};
    std::atomic<bool> lost{false};
    // Guard the tracker as one consistent snapshot with owned_at_ns.
    std::mutex stats_mutex;
    // When the selection was taken (steady clock, ns): the origin of the
    // elapsed time handed to the tracker and of the stamps it hands back.
    std::int64_t owned_at_ns = 0;
    lwf::x11sel::PasteRequestTracker paste_tracker;

    Impl() = default;
    ~Impl() { Release(); }

    Impl(const Impl&) = delete;
    Impl& operator=(const Impl&) = delete;

    void Release() {
        std::lock_guard<std::mutex> lock(release_mutex);
        stop.store(true);
        if (event_thread.joinable()) {
            event_thread.join();
        }
        if (display != nullptr) {
            if (window != None) {
                // While we own the selection this drops the ownership: the
                // clipboard becomes unowned rather than stale.
                XDestroyWindow(display, window);
                window = None;
            }
            // INVARIANT (os/X11ErrorTrap.h): the owned display is synced
            // before the layer closes. The event thread's last replies can
            // fail on a requestor that died meanwhile (BadWindow on
            // X_ChangeProperty / X_SendEvent); the error replies are still
            // in flight here and must be dispatched while this layer still
            // owns the connection - below it sits the daemon's exit(1).
            XSync(display, False);
        }
        trap.reset();
        if (display != nullptr) {
            XCloseDisplay(display);
            display = nullptr;
        }
        held.store(false);
    }

    std::string AtomName(Atom atom) const {
        char* name = XGetAtomName(display, atom);
        if (name == nullptr) {
            return std::string();
        }
        std::string result(name);
        XFree(name);
        return result;
    }

    // Answers one SelectionRequest (ICCCM 2.4): the reply carries the
    // property that holds the data, or None when the target is refused.
    void ServeRequest(const XSelectionRequestEvent& request) {
        XSelectionEvent reply{};
        reply.type = SelectionNotify;
        reply.display = display;
        reply.requestor = request.requestor;
        reply.selection = request.selection;
        reply.target = request.target;
        reply.time = request.time;
        reply.property = None;  // refused unless a branch below fills it

        // ICCCM 2.4 deprecated property None but tolerates it: the target
        // atom names the property then.
        const Atom property = request.property != None ? request.property : request.target;
        Atom type = None;
        int format = 0;
        const unsigned char* data = nullptr;
        int count = 0;
        std::string encoded;  // keeps the bytes alive through XChangeProperty
        // Set when the reply carries the dictation's text (a data target),
        // as opposed to the ICCCM bookkeeping above: only that counts as
        // the paste (PasteRequestTracker).
        bool served_text = false;
        // ICCCM 2.2: a request stamped before this ownership began was meant
        // for the previous owner; it is refused like an unsupported target.
        const bool in_period = lwf::x11sel::RequestTimeWithinOwnership(
            static_cast<std::uint32_t>(request.time), static_cast<std::uint32_t>(owned_since));
        if (request.selection == clipboard && request.requestor != None && in_period) {
            if (request.target == timestamp_atom) {
                type = XA_INTEGER;
                format = 32;  // 32-bit items are passed as long
                data = reinterpret_cast<const unsigned char*>(&owned_since);
                count = 1;
            } else if (request.target == targets_atom) {
                type = XA_ATOM;
                format = 32;
                data = reinterpret_cast<const unsigned char*>(offered_atoms.data());
                count = static_cast<int>(offered_atoms.size());
            } else {
                const std::string name = AtomName(request.target);
                if (lwf::x11sel::ShouldServeTarget(name, lwf::x11sel::OfferedTargets())) {
                    served_text = true;
                    encoded = lwf::x11sel::EncodeSelectionText(name, text);
                    // ICCCM 2.6.2: TEXT is polymorphic and never the type of
                    // the property; the Latin-1 targets answer as STRING.
                    type = lwf::x11sel::IsLatin1Target(name) ? XA_STRING : request.target;
                    format = 8;
                    data = reinterpret_cast<const unsigned char*>(encoded.data());
                    count = static_cast<int>(encoded.size());
                }
            }
        }
        if (data != nullptr) {
            const unsigned long first_serial = XNextRequest(display);
            XChangeProperty(display, request.requestor, property, type, format, PropModeReplace,
                            data, count);
            const unsigned long last_serial = XNextRequest(display) - 1;
            // The requestor must never be told of a property that was not
            // written (it would wait for, or read, nothing). The write's
            // error - BadWindow on a requestor that died meanwhile, BadAlloc
            // on a server out of memory - is dispatched here and now, and
            // the reply is refused when the failed serial is the write's.
            XSync(display, False);
            const unsigned long failed_serial = g_owner_error_serial.load();
            if (failed_serial >= first_serial && failed_serial <= last_serial) {
                lwf::Log::Info("x11 clipboard owner: the property write failed; refusing the "
                               "request");
                reply.property = None;
            } else {
                reply.property = property;
            }
        }
        if (reply.property != None) {
            // Counted before the requestor is told: the SelectionNotify below
            // is what releases a waiting requestor, which then reads the
            // count at once (observed under ThreadSanitizer: served == 0 right
            // after the reply when the count followed the notify).
            const std::int64_t now_ns = SteadyToNs(std::chrono::steady_clock::now());
            const int elapsed_ms = static_cast<int>((now_ns - owned_at_ns) / 1000000);
            const std::lock_guard<std::mutex> lock(stats_mutex);
            // Pure decision (PasteRequestTracker): the windows served during
            // the grace window never count as the paste, and neither does a
            // bookkeeping reply (TIMESTAMP, TARGETS) - only the text does.
            paste_tracker.Counts(request.requestor, elapsed_ms, !counting.load(), served_text);
        }
        XSendEvent(display, request.requestor, False, NoEventMask,
                   reinterpret_cast<XEvent*>(&reply));
        XFlush(display);
    }

    void EventLoop() {
        while (!stop.load()) {
            if (XPending(display) == 0) {
                struct pollfd fd {};
                fd.fd = ConnectionNumber(display);
                fd.events = POLLIN;
                const int rc = ::poll(&fd, 1, kPollTimeoutMs);
                if (rc < 0) {
                    if (errno == EINTR) {
                        continue;
                    }
                    lwf::Log::Warning("x11 clipboard owner: poll failed (errno " +
                                      std::to_string(errno) + "); stopping the event loop");
                    break;
                }
                if (rc == 0) {
                    continue;  // timeout: re-check the stop flag
                }
                if ((fd.revents & (POLLERR | POLLNVAL)) != 0 ||
                    ((fd.revents & POLLHUP) != 0 && (fd.revents & POLLIN) == 0)) {
                    // The connection is gone; Xlib's I/O error handler owns
                    // the process-level reaction. Nothing more to serve.
                    break;
                }
            }
            XEvent event {};
            while (!stop.load() && XPending(display) > 0) {
                XNextEvent(display, &event);
                if (event.type == SelectionRequest) {
                    ServeRequest(event.xselectionrequest);
                } else if (event.type == SelectionClear &&
                           event.xselectionclear.selection == clipboard) {
                    // Another client took the selection: the clipboard is no
                    // longer ours to describe or restore.
                    held.store(false);
                    lost.store(true);
                }
            }
        }
        // Whatever ended the loop - the stop flag, a failed poll or a dead
        // connection - nothing answers requests on this connection any more.
        // Say so before anything else: the injector's takeover wait polls
        // held for the SelectionClear of its restore copy, which a loop that
        // stopped on a failed poll never reads; without this it would wait
        // out its whole bound and leave the owner unreleased.
        held.store(false);
        XFlush(display);
    }
};

X11SelectionOwner::X11SelectionOwner() : impl_(new Impl) {}

X11SelectionOwner::~X11SelectionOwner() {
    impl_->Release();
}

void X11SelectionOwner::Release() {
    impl_->Release();
}

LinuxSelectionOwner::RequestStats X11SelectionOwner::RequestsServed() const {
    const std::lock_guard<std::mutex> lock(impl_->stats_mutex);
    RequestStats stats;
    stats.served = impl_->paste_tracker.counted();
    // The tracker stamps a counted request with its elapsed time; the stamp
    // is put back on the steady clock for the injector.
    const int last_ms = impl_->paste_tracker.last_counted_ms();
    if (last_ms >= 0) {
        stats.last =
            SteadyFromNs(impl_->owned_at_ns + static_cast<std::int64_t>(last_ms) * 1000000);
    }
    return stats;
}

bool X11SelectionOwner::OwnershipHeld() const {
    return impl_->held.load();
}

bool X11SelectionOwner::LostToAnotherClient() const {
    return impl_->lost.load();
}

bool X11SelectionOwner::Own(const std::string& text) {
    // A reused object starts from a closed connection - also when this call
    // is refused below, so nothing of an earlier ownership stays held.
    impl_->Release();
    g_owner_error_serial.store(0);

    impl_->display = XOpenDisplay(nullptr);
    Display* display = impl_->display;
    if (display == nullptr) {
        return false;
    }
    impl_->trap = std::make_unique<lwf::x11trap::X11ErrorTrap>(&OwnerErrorHandler, display);

    // DECISION: the cap follows the server this connection talks to. Both
    // Xlib maxima are in 4-byte units (live-checked on Xvfb: 65535 and
    // 4194303, so 262140 and 16777212 bytes; a 5 MiB property write succeeds,
    // 16777188 bytes fails with BadLength). The extended maximum is zero
    // without BIG-REQUESTS, where the 16-bit request length bounds a request
    // to XMaxRequestSize units: a 1 MiB dictation is served only with the
    // extension. Anything larger goes through xclip (INCR).
    const long extended_units = XExtendedMaxRequestSize(display);
    const long max_request_units =
        extended_units > 0 ? extended_units : XMaxRequestSize(display);
    const std::size_t cap = lwf::x11sel::ServeCapBytes(max_request_units * 4);
    if (text.size() > cap) {
        lwf::Log::Debug("dictation above the in-process clipboard cap of " + std::to_string(cap) +
                        " bytes on this server; using xclip");
        impl_->Release();
        return false;
    }
    impl_->clipboard = XInternAtom(display, "CLIPBOARD", False);
    impl_->targets_atom = XInternAtom(display, "TARGETS", False);
    impl_->timestamp_atom = XInternAtom(display, "TIMESTAMP", False);
    impl_->offered_atoms.clear();
    for (const std::string& name : lwf::x11sel::OfferedTargets()) {
        impl_->offered_atoms.push_back(XInternAtom(display, name.c_str(), False));
    }
    impl_->window = XCreateSimpleWindow(display, DefaultRootWindow(display), 0, 0, 1, 1, 0, 0, 0);

    // The acquisition must be stamped with a server time: ICCCM has the
    // owner answer TIMESTAMP with it, and Xlib's CurrentTime cannot be read
    // back. A property change on our own window is the standard round trip
    // that yields one.
    const Atom probe_property = XInternAtom(display, "LWF_SELECTION_TIMESTAMP", False);
    XSelectInput(display, impl_->window, PropertyChangeMask);
    XChangeProperty(display, impl_->window, probe_property, XA_STRING, 8, PropModeReplace,
                    reinterpret_cast<const unsigned char*>(""), 0);
    XFlush(display);
    struct pollfd fd {};
    fd.fd = ConnectionNumber(display);
    fd.events = POLLIN;
    XEvent event {};
    Window window = impl_->window;
    bool stamped = false;
    if (window == None) {
        stamped = false;
    } else {
        // Bounded wait: XIfEvent would block forever if the property change
        // ever failed (no PropertyNotify would follow).
        for (int waited_ms = 0; !stamped && waited_ms < kTimestampWaitMs; waited_ms += 10) {
            if (::poll(&fd, 1, 10) < 0 && errno != EINTR) {
                break;
            }
            while (XCheckIfEvent(display, &event, IsOwnPropertyNotify,
                                reinterpret_cast<XPointer>(&window)) == True) {
                stamped = true;  // keep the newest stamp
            }
        }
    }
    if (!stamped) {
        lwf::Log::Info("x11 clipboard owner: no server timestamp; using xclip");
        impl_->Release();
        return false;
    }
    const Time stamp = event.xproperty.time;

    XSetSelectionOwner(display, impl_->clipboard, impl_->window, stamp);
    // Dispatch every error the requests above produced inside the trap.
    XSync(display, False);
    if (g_owner_error_serial.load() != 0 ||
        XGetSelectionOwner(display, impl_->clipboard) != impl_->window) {
        lwf::Log::Info("x11 clipboard owner: could not take the clipboard selection; using xclip");
        impl_->Release();
        return false;
    }

    impl_->text = text;
    impl_->owned_since = stamp;
    impl_->held.store(true);
    impl_->lost.store(false);
    impl_->stop.store(false);
    impl_->counting.store(false);
    {
        const std::lock_guard<std::mutex> lock(impl_->stats_mutex);
        impl_->owned_at_ns = SteadyToNs(std::chrono::steady_clock::now());
        impl_->paste_tracker.Reset();
    }
    impl_->event_thread = std::thread([this] { impl_->EventLoop(); });

    // Watcher grace (kWatcherGraceMs): selection watchers inspect every new
    // owner within milliseconds; those requests are served here but are not
    // the paste (PasteRequestTracker keeps their windows out of the count),
    // and the paste keystroke only goes out once this wait is over.
    std::this_thread::sleep_for(std::chrono::milliseconds(lwf::x11sel::kWatcherGraceMs));
    // DECISION: a clipboard manager that takes ownership (Klipper, CopyQ)
    // fetches the text from the new owner and sets itself as owner within
    // milliseconds - inside the grace window just waited out - and the
    // SelectionClear it causes has normally been read by the event thread
    // by now. Reporting success for a selection another client holds would
    // hand the injector an owner whose first poll gives up: nothing left to
    // observe and the previous text never restored. The xclip path, with
    // its timed readback-and-compare, is the honest answer. (A clear that
    // lands after this check is caught by the injector, which falls back to
    // that same timed restore when the owner reports the selection lost.)
    // held is also cleared when the event loop stops (a failed poll or a
    // dead connection, see EventLoop()), so a cleared held flag alone does
    // not mean another client took the selection: the message names both.
    if (!impl_->held.load()) {
        lwf::Log::Info("x11 clipboard owner: selection ownership was lost or the event loop "
                       "stopped during the grace window; using xclip");
        impl_->Release();
        return false;
    }
    impl_->counting.store(true);
    return true;
}
