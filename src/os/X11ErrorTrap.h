#pragma once

// FD2 (RV-FD N1/N2/N3, post-fix-wave follow-up): the shared X11 error-trap
// guard used by BOTH trap users in the daemon - the FR-09 focus probe
// (os/ActiveWindow.cpp) and the listener's XGrabKey bursts
// (os/LinuxHotkeyListener.cpp).
//
// WHY THIS EXISTS. XSetErrorHandler is PROCESS-global, not per-display, and
// since 5366b0b there are two trap users. That exposed three latent defects
// (all live-demonstrated by the RV-FD review against a real X server):
//
//   N1  Delegation bottomed out at Xlib's DEFAULT handler. The first
//       XSetErrorHandler call in a process returns the default handler's
//       POINTER (live: identical to &_XDefaultError on libX11 1.8.12),
//       never null, so the old "null previous means the default was
//       installed -> swallow" branch was dead code; a delegated error no trap
//       owned reached the default handler, which prints and calls exit(1).
//   N2  Restores were not LIFO-safe across trap users: a re-grab's restore
//       landing inside an open probe trap overthrew the probe handler (a
//       subsequent probe BadWindow then hit the DEFAULT handler -> exit(1),
//       the W04-1 crash resurrected in that interleaving) and the probe's
//       own later restore leaked GrabErrorHandler globally.
//   N3  The per-user globals (owner display pointer, previous-handler
//       pointer) were plain and written/read across threads in the delegate
//       path - technically UB, benign in practice.
//
// THE GUARD. One RAII object per trap window. Install and restore run under
// one process-wide mutex together with the registry reads of the dispatch
// path, and the registry keeps a LAYER STACK (back = innermost = the
// currently installed handler). Each layer remembers the handler that was
// global when it installed. A restore by the innermost layer puts that exact
// handler back; a restore by an OUTER layer (a layer above it is still open -
// possible and legal) only splices itself out of the captured chains and
// leaves the installed handler alone (the still-open inner layer keeps
// receiving errors, and the closed layer's handler is never called through a
// stale captured pointer); the outermost restore puts back the true
// original. Delegation walks the LIVE registry instead of captured
// pointers, and the bottom of the chain - the handler that was global when
// the outermost open layer installed - is compared against the
// default-handler sentinel: an error no open layer claims is RECORDED on
// that outermost layer (the error's natural recipient once the transient
// layers above it are gone) and swallowed instead of reaching the default
// handler's exit(1) (N1). The registry lives under the mutex and the
// recorded flags are atomics (N3).
//
// DEFAULT-HANDLER REALITY, honestly (this file does NOT pretend a null
// previous exists): libX11 1.8.12 was live-verified in this sandbox -
// XSetErrorHandler's first return equals &_XDefaultError (an exported
// symbol, nm -D: "T _XDefaultError"); XSetErrorHandler(nullptr) RESETS to
// the default handler and returns the prior handler; a real error dispatched
// under the default handler prints "X Error of failed request" and exits 1.
// The sentinel is therefore the &_XDefaultError pointer (plus a raw null,
// for any implementation that stores NULL instead of resetting), compared
// by POINTER IDENTITY ONLY - the default handler is never called through.
//
// REQUIREMENTS ON USERS (both current users satisfy them):
//   - a trap handler function has AT MOST ONE open layer at a time (the
//     probe is a single engine-thread call site; the grab is
//     worker-thread-sequential). Delegation identifies layers by handler
//     pointer and a per-thread floor, which stays correct for a handler
//     used by more than one open layer, but the simple one-layer rule is
//     the supported mode;
//   - a handler asks OwnsDisplay() first, records its own state when true,
//     and otherwise delegates via Delegate();
//   - XSync the owned display before the layer closes, so every error the
//     trap's own requests produced is dispatched inside the trap (the
//     existing discipline at both call sites).

#ifdef LWF_HAVE_X11

#include <X11/Xlib.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <vector>

// libX11's default error handler (see "DEFAULT-HANDLER REALITY" above).
// Declared only to take its address as the N1 sentinel; never called.
extern "C" int _XDefaultError(Display* dpy, XErrorEvent* event);  // NOLINT

namespace lwf {
namespace x11trap {

class X11ErrorTrap {
public:
    // Installs <handler> as the process-global Xlib error handler for this
    // object's lifetime, owning the errors of <owner> (its Display*).
    // Serialized with every other trap layer in the process (FD2/N2).
    explicit X11ErrorTrap(XErrorHandler handler, Display* owner) {
        Registry& r = RegistryRef();
        std::lock_guard<std::mutex> lock(r.mutex);
        // XSetErrorHandler's return is the handler that was global below
        // this new layer: the layer that was innermost, or - when the stack
        // was empty - whatever was installed before any of our traps (the
        // true original, foreign handler or Xlib's default).
        const XErrorHandler previous = XSetErrorHandler(handler);
        r.layers.push_back(Layer{r.next_id, handler, previous, owner, &foreign_});
        id_ = r.next_id;
        r.next_id += 1;
    }

    // Restores with LIFO discipline (FD2/N2): see the class comment. Runs on
    // exception unwind too, which also closes the old leak a throw between
    // install and restore (e.g. ComputeGrabs' bad_alloc) could previously
    // leave behind.
    ~X11ErrorTrap() {
        Registry& r = RegistryRef();
        std::lock_guard<std::mutex> lock(r.mutex);
        std::size_t idx = r.layers.size();
        for (std::size_t i = r.layers.size(); i-- > 0;) {
            if (r.layers[i].id == id_) {
                idx = i;
                break;
            }
        }
        if (idx == r.layers.size()) {
            return;  // defensive: this layer was already restored
        }
        const XErrorHandler my_handler = r.layers[idx].handler;
        const XErrorHandler my_previous = r.layers[idx].previous;
        const bool was_innermost = (idx + 1 == r.layers.size());
        // Splice this layer out of every captured chain above it, so a later
        // delegation or restore never references the handler of a layer
        // that just closed (the stale-pointer half of N2).
        for (std::size_t i = idx + 1; i < r.layers.size(); ++i) {
            if (r.layers[i].previous == my_handler) {
                r.layers[i].previous = my_previous;
            }
        }
        r.layers.erase(r.layers.begin() + static_cast<std::ptrdiff_t>(idx));
        if (was_innermost) {
            // The innermost restore puts back EXACTLY the handler that was
            // global when this layer installed: the layer below us (still
            // open), or - when we were the outermost - the true original.
            XSetErrorHandler(r.layers.empty() ? my_previous
                                               : r.layers.back().handler);
        }
        // A NON-innermost restore (a layer above us is still open) touches
        // nothing globally: the installed handler belongs to that still-open
        // layer, and this layer has been spliced out of every chain above -
        // the exact interleaving that used to overthrow the open probe trap
        // and leak a handler globally (N2).
    }

    X11ErrorTrap(const X11ErrorTrap&) = delete;
    X11ErrorTrap& operator=(const X11ErrorTrap&) = delete;

    // FD2/N1: true when an error was delegated past EVERY open layer (no
    // layer claimed it: a display none of them owns, or an error code this
    // layer records selectively) and the guard recorded it here instead of
    // letting it reach Xlib's default handler, which would exit(1) the
    // daemon. The recording lands on the layer whose delegation reached
    // the bottom of the chain - the OUTERMOST open layer, i.e. the error's
    // natural recipient once the transient layers above it are gone (with
    // a single trap open, that layer is the trap itself). Callers fold this
    // into their existing best-effort outcome.
    bool ForeignErrorRecorded() const { return foreign_.load(); }

    // Trap-handler side: does the innermost open layer installed by this
    // handler own <display>? Check this first; on false, Delegate().
    static bool OwnsDisplay(XErrorHandler handler, Display* display) {
        Registry& r = RegistryRef();
        std::lock_guard<std::mutex> lock(r.mutex);
        const std::size_t idx = FindLayer(r, handler, ExecutingLayerId());
        return idx != r.layers.size() && r.layers[idx].owner == display;
    }

    // Trap-handler side: hand an error this layer does not own down the
    // chain of open layers (each layer's handler sees it and applies its
    // own recording rules - the W04-3 chained delegation, now resolved
    // against the live registry instead of captured pointers). An error no
    // open layer claims is recorded on the outermost open layer and
    // swallowed (N1): the alternative at the bottom of the chain is
    // Xlib's DEFAULT handler, which prints and exits - there is no null
    // "previous" to branch on. A genuine foreign handler installed below
    // our whole stack still receives its errors (delegated by pointer,
    // not swallowed).
    static int Delegate(XErrorHandler handler, Display* display, XErrorEvent* event) {
        Registry& r = RegistryRef();
        XErrorHandler next = nullptr;
        std::uint64_t next_id = 0;
        bool foreign = false;
        {
            std::lock_guard<std::mutex> lock(r.mutex);
            const std::size_t idx = FindLayer(r, handler, ExecutingLayerId());
            if (idx == r.layers.size()) {
                // This layer closed while the error was in flight (a restore
                // raced this dispatch): nowhere to record, nothing below to
                // delegate to - swallow, the trap discipline (never exit
                // the daemon from in here).
                return 0;
            }
            if (idx == 0) {
                // Outermost open layer: below it sits the handler that was
                // global when this layer installed.
                next = r.layers[0].previous;
                if (next == nullptr || next == &_XDefaultError) {
                    // N1: the true bottom is Xlib's DEFAULT handler (or a
                    // raw null install). Record on this outermost layer -
                    // the error's natural recipient once the transient
                    // layers above it are gone - and swallow. The recorded
                    // flag is what callers check.
                    r.layers[0].foreign->store(true);
                    return 0;
                }
                // A real foreign handler: its errors are its own. Called
                // AFTER the lock is released below (RV-FD2 NN1: the foreign
                // handler may itself use the trap guard, so calling it with
                // the registry mutex held was an inconsistent latent
                // self-deadlock).
                foreign = true;
            } else {
                next = r.layers[idx - 1].handler;
                next_id = r.layers[idx - 1].id;
            }
        }
        if (foreign) {
            return next(display, event);
        }
        // Execute the layer below without holding the mutex (its handler
        // may record, log, or delegate back into the registry), pinned to
        // that layer's identity so its own lookups stay below this one
        // even if the same handler function backs several layers.
        const FloorScope floor(next_id);
        return next(display, event);
    }

private:
    struct Layer {
        std::uint64_t id;             // stable identity (indices shift on erase)
        XErrorHandler handler;        // the trap handler this layer installed
        XErrorHandler previous;      // global handler below this layer
        Display* owner;              // the display whose errors are ours
        std::atomic<bool>* foreign;  // N1 recording flag (caller-owned)
    };

    struct Registry {
        std::mutex mutex;       // serializes every layer operation (N2/N3)
        std::vector<Layer> layers;  // back() = innermost = installed handler
        std::uint64_t next_id = 1;
    };

    static Registry& RegistryRef() {
        static Registry registry;  // one process-wide registry (inline merge)
        return registry;
    }

    static constexpr std::uint64_t kNoLayerId =
        UINT64_MAX;  // direct dispatch: no delegation floor yet

    // The id of the layer currently executing on THIS thread via delegation
    // (kNoLayerId = direct Xlib dispatch). Function-local static in an
    // inline function: one shared entity, one instance per thread (N3).
    static std::uint64_t& ExecutingLayerId() {
        static thread_local std::uint64_t id = kNoLayerId;
        return id;
    }

    // RAII pin of the delegation floor around a below-layer handler call.
    struct FloorScope {
        std::uint64_t saved;
        explicit FloorScope(std::uint64_t layer_id)
            : saved(ExecutingLayerId()) {
            ExecutingLayerId() = layer_id;
        }
        ~FloorScope() { ExecutingLayerId() = saved; }
        FloorScope(const FloorScope&) = delete;
        FloorScope& operator=(const FloorScope&) = delete;
    };

    // Topmost open layer installed by <handler> with id <= <ceiling>
    // (delegation executes layers downward; the ceiling keeps a layer
    // invoked by delegation from re-identifying as a layer above it).
    // r.layers.size() when there is none.
    static std::size_t FindLayer(Registry& r, XErrorHandler handler,
                                 std::uint64_t ceiling) {
        for (std::size_t i = r.layers.size(); i-- > 0;) {
            if (r.layers[i].id > ceiling) {
                continue;  // above the delegation floor
            }
            if (r.layers[i].handler == handler) {
                return i;
            }
        }
        return r.layers.size();
    }

    std::uint64_t id_ = 0;
    std::atomic<bool> foreign_{false};
};

}  // namespace x11trap
}  // namespace lwf

#endif  // LWF_HAVE_X11
