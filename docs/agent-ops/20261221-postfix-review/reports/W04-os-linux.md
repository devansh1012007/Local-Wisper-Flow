# W04 Linux OS layer — post-fix review (2026-12-21)

Scope: all 17 src/os files listed in the task, headers + impl read in full; cross-module
paths traced end-to-end (daemon signal/reload loop in src/main.cpp, engine inject
sequencing in src/core/DictationEngine.cpp + StreamingDictation.cpp, trigger-socket
interface in src/cli/TriggerSocket.cpp, TUI F2 save in src/ui/tui/TuiApp.cpp).
Known-item exclusions honored (D-2/3/4/9/10/12, N-1 as fixed, N-4 as fixed, everything
DONE in docs/PROGRESS.md). Static review only, per sandbox limits.

## Findings summary

| ID | Sev | Cat | Location | One-line |
|---|---|---|---|---|
| W04-1 | P2 | bug | src/os/ActiveWindow.cpp:120-122,185 (reached from src/os/LinuxTextInjector.cpp:419) | A destroyed/stale focused-window XID in the FR-09 probe triggers Xlib's *default* X error handler → daemon exit(1) mid-dictation |
| W04-2 | P2 | edge | src/os/LinuxTextInjector.cpp:224-238,241-248 | Typed injection ignores XKB state (active layout group, CapsLock): multi-group keyboards inject the wrong glyphs, CapsLock inverts letter case — silently, with no clipboard fallback |
| W04-3 | P3 | edge | src/os/LinuxHotkeyListener.cpp:54-61,405-414,474-481 | GrabErrorHandler is process-global: during grab/re-grab windows it misattributes and data-races X errors arriving on the injector/probe displays from other threads |
| W04-4 | P3 | edge | src/os/LinuxHotkeyListener.h:53-67 (applied at src/os/LinuxHotkeyListener.cpp:602-606) | On servers without detectable autorepeat, the fallback repeat filter drops the REAL release of a key held through repeats → hold-to-talk records to the 30 s cap |
| W04-5 | P3 | bug | src/os/LinuxKeysym.cpp:303-310 | ParseKeysymName("f999999999999999999999") throws std::out_of_range instead of returning nullopt, violating its documented contract (latent: no production caller today) |

## Detail

### W04-1 — FR-09 focus probe can kill the daemon via Xlib's default error handler (P2)

**What.** `LinuxTextInjector::InjectText` runs the focus guard on every dictation
(src/os/LinuxTextInjector.cpp:419-421 → `focus_probe_` → `ResolveFocusedWindowOwner`).
That function opens its own Display (src/os/ActiveWindow.cpp:156), reads
`_NET_ACTIVE_WINDOW` from the root, then issues a second `XGetWindowProperty` on the
window XID it just obtained (src/os/ActiveWindow.cpp:185) — and, on the
`XGetInputFocus` fallback (src/os/ActiveWindow.cpp:175), on the focus window. Xlib
reports `BadWindow` for a destroyed XID *asynchronously through the process-wide error
handler*. No handler is installed anywhere on this path: the only `XSetErrorHandler`
calls in the tree are the temporary grab-scoped installs in
src/os/LinuxHotkeyListener.cpp:406/414 and 475/481, and they exist only around
`XGrabKey` bursts. At every other moment — i.e. essentially always — the default
handler is active, which prints to stderr and calls `exit(1)`.

**Why it matters.** The window XID read from `_NET_ACTIVE_WINDOW` can be stale (the WM
updates it asynchronously; an app that gained focus and died moments before dictation
ends leaves a dead XID in the property), or the window can be destroyed between the
two round trips. The engine worker thread calls the probe for the transcript that was
just produced; the whole daemon then dies with exit code 1 and the dictation is lost.
`systemd --user` recovers it only when autostart is enabled (Restart=on-failure,
src/cli/Autostart.cpp:117) — a bare `--daemon` run just ends.

**Suggested fix.** In `ResolveFocusedWindowOwner`, bracket both property reads with the
same idiom the listener already uses: save `XSetErrorHandler`, install a recorder that
returns 0, `XSync(display, False)`, restore; a recorded error maps to
`FocusedWindowOwner::Unknown` (the documented best-effort outcome). Keep the
global-handler caveat of W04-3 in mind (record + restore around a very short window is
exactly the listener's proven pattern).

**Confidence.** High on the mechanism (XGetWindowProperty generates BadWindow; the
default handler exits; no handler is installed on this path — verified by repo-wide
grep). Medium on real-world frequency (the destroy race is sub-millisecond, the stale
property case is wider); impact is a full daemon crash on the hottest path of the
product, hence P2.

### W04-2 — typed injection ignores XKB state: active group and CapsLock (P2)

**What.** `InjectViaTyping` resolves each keysym with `XKeysymToKeycode`
(src/os/LinuxTextInjector.cpp:224) — which searches the *core* keysym table, i.e. **all
layout groups** — then verifies the keysym only against group 0 levels via
`XkbKeycodeToKeysym(display, keycode, 0, 0/1)` (src/os/LinuxTextInjector.cpp:229-237)
and finally taps the keycode with `XTestFakeKeyEvent` (src/os/LinuxTextInjector.cpp:
242-248). The server translates synthetic keycodes with the **currently locked group**,
and clients (GTK/Qt) translate the delivered keycode with the current group as well.

Two consequences, both silent:

1. *Multi-group layouts.* On the very common "us + <second layout>" setup with the
   non-Latin group active (e.g. Russian), `XKeysymToKeycode(XK_h)` returns the keycode
   whose group-0 level-0 keysym is 'h'; group-0 verification passes, so the plan is
   built and tapped — and the focused app receives the group-1 glyph (Cyrillic 'р').
   Every dictation is garbled with **no fallback**, because the clipboard path is only
   taken when the keysym is absent from group 0 (src/os/LinuxTextInjector.cpp:224-236),
   which is not the case here.
2. *CapsLock.* The plan adds Shift for every uppercase letter
   (src/os/LinuxTextInjector.cpp:232-233). With LockMask set, Shift+letter inverts the
   case in the target app, so "Hello world" lands as "hello world". No Lock state is
   consulted (`XkbGetState` appears nowhere in src/; verified by grep).

**Why it matters.** The product is English-first (documented), but the user's *keyboard*
can still carry a second group or a locked CapsLock; the failure is silent text
corruption in the primary UX (typing path is preferred over clipboard on X11).

**Suggested fix.** Read the live XKB state once per injection
(`XkbGetState(display, XkbUseCoreKbd, &state)`): (a) verify the keysym against
`state.group` (fall back to clipboard when it is not at the *current* group's level 0/1
— or `XkbLockGroup` the resolved group for the duration of the plan and restore
afterwards); (b) when `state.locked_mods & LockMask`, invert (or skip) the Shift
decision, or degrade that dictation to the clipboard path.

**Confidence.** High on the semantics (XKeysymToKeycode searches the flattened core map
covering all groups; XTest events are translated in the current group; Shift inverts
under CapsLock). High that nothing today compensates — no group/Lock handling exists
anywhere in src/ or the test suite (grep: only grab-mask LockMask tests in
tests/test_linux_hotkey_x11.cpp).

### W04-3 — process-global grab error handler misattributes and races cross-display errors (P3)

**What.** `XSetErrorHandler` is process-global, not per-Display. While the listener
worker has `GrabErrorHandler` installed — at Start and on every SIGHUP re-grab, i.e.
every TUI F2 save — an asynchronous error on any *other* connection (the injector's
`Impl` Display, or the FR-09 probe's per-call Display, both used by the engine thread)
is dispatched to `GrabErrorHandler` on that engine thread
(src/os/LinuxHotkeyListener.cpp:54-61), writing `g_grab_errors` while the worker reads
it after its own `XSync` (src/os/LinuxHotkeyListener.cpp:405-414, 474-481).

**Why it matters.** (a) A BadWindow from the probe (W04-1) during that window is
misfiled as `bad_value`/`bad_access`, producing a misleading startup warning or a false
"hotkey re-grab hit BadAccess" error log; (b) the plain-struct write/read across
threads is a technical data race (benign on bools, TSan-visible). The window is
milliseconds wide, hence P3.

**Suggested fix.** Make `GrabErrorHandler` reentrancy-safe and display-scoped: store the
listener's `Display*` next to the flags, record only when
`event->display == g_grab_display`, and use `std::atomic<bool>` for the flags. (W04-1's
own recorder then needs the same display guard.)

**Confidence.** High on the global-handler semantics; the consequence is limited to
misleading logs plus a benign race, hence P3.

### W04-4 — fallback autorepeat filter drops the real release after a held key repeats (P3)

**What.** On servers where `XkbSetDetectableAutoRepeat` fails
(src/os/LinuxHotkeyListener.cpp:390-397), the keycode-keyed filter classifies *every*
KeyRelease within 50 ms of the same keycode's last press as a synthetic repeat release
(`X11AutoRepeatFilter::ShouldDrop`, src/os/LinuxHotkeyListener.h:53-67). But each
repeat KeyPress refreshes `last_press_ms_`, so after a key is held through one repeat
interval, the final **genuine** release also arrives ~25 ms after the last repeat press
and is dropped. The tracker never sees the PTT release; recording then ends only via
the engine's 30 s `max_recording_ms` cap or the 35 s stuck-key guard
(src/core/HotkeyTracker.h:35 — which does emit a synthetic PttRelease, verified in
`HotkeyTracker::Tick`, src/core/HotkeyTracker.cpp:189-211). The pinned tests
(tests/test_hotkey.cpp:488-519) cover only single press/short-release pairs, not a
release after a repeat streak.

**Why it matters.** Only the defense-in-depth path is affected (stock Xorg supports
detectable autorepeat, and then the filter is bypassed at
src/os/LinuxHotkeyListener.cpp:602-606), but on exactly the servers the fallback exists
for, *every* hold longer than the repeat threshold over-records to the cap.

**Suggested fix.** Classify with one event of lookahead: buffer a suspicious release
and drop it only if a press for the same keycode follows within the window (or track a
per-key "press streak" and treat a release after ≥2 consecutive presses as real-only-
if-no-further-press; the deferred variant is the standard robust shape).

**Confidence.** High on the logic trace (the drop condition is literally
`now - last_press < 50` with the press timestamp refreshed by repeats); P3 because the
affected server class is rare and the damage is bounded by the recording caps.

### W04-5 — ParseKeysymName can throw instead of returning nullopt (P3)

**What.** The `f<number>` branch calls `std::stoi(text.substr(1))`
(src/os/LinuxKeysym.cpp:305) outside any try/catch; a long numeric suffix
("f999999999999999999999") throws `std::out_of_range`. The function's contract
(src/os/LinuxKeysym.h:92-95: "nullopt when not understood") and its own 0x branch
(src/os/LinuxKeysym.cpp:311-320, wrapped) both promise otherwise.

**Why it matters.** Latent only: grep shows no production caller (tests are the sole
consumer — tests/test_linux_keysym.cpp:134-145), but the header advertises it for
"user-entered strings", i.e. it is the intended seam for a future TUI hotkey editor,
where a paste could crash the caller.

**Suggested fix.** Wrap the stoi in the same try/catch as the 0x branch (or clamp the
digit count before parsing, mirroring `f25` handling at src/os/LinuxKeysym.cpp:305-309).

**Confidence.** Certain (std::stoi throws out_of_range; the call is unwrapped).

## Verified-clean areas

- **evdev backend (hotplug / permissions / reads / repeat / mid-read death):** natural
  ordering + capability probe + per-scan cap and cumulative N-1 bound are coherent
  (src/os/LinuxHotkeyEvdev.cpp:188-265); periodic 5 s hot-add rescan with path dedupe
  (345-363); dead fds closed on POLLERR/HUP (400-411) with empty-set re-scan (319-336);
  permission denial surfaces as an explicit `input`-group message at Start
  (LinuxHotkeyEvdev.cpp:493-497) and as per-device "open failed: …" log lines (143,
  194-196); `value == 2` autorepeat filtered (593-595); the read loop treats any
  non-24-byte result as drained/gone and the poller reaps the fd on the next
  POLLHUP (582-619); frozen 24-byte input_event ABI matches amd64; std::thread failure
  closes the fds and unwedges flags (501-523); Stop's early return is safe because
  RunLoop has no self-exit path. Clean.
- **SingleInstance:** flock is kernel-dropped on crash (stale file re-opened with
  O_CREAT, ftruncate-then-write pid with EINTR loop, src/os/SingleInstance.cpp:146-190);
  O_NOFOLLOW + explicit 0600 (147); $XDG_RUNTIME_DIR accepted only when absolute +
  existing directory + euid-owned, evaluated through `stat` so a symlinked runtime dir
  is judged by its owned target (61-81); per-user fallback dir means no cross-user
  lock/socket collision; tri-state Result keeps "cannot lock" distinct from
  "already running". Clean. (TriggerSocket derives its per-user path with the same
  validation, src/cli/TriggerSocket.cpp:92-113 — no collision surface found.)
- **LinuxProcess:** zombie reaping is sound — refcounted, mutex-serialized reaping
  disposition held over fork+wait (175-234), WNOHANG supervision loop with EINTR-tolerant
  blocking waits after SIGKILL (329-359, 314-317); SIGPIPE blocked thread-locally and
  drained via zero-timeout sigtimedwait (104-171); deadline-aware non-blocking stdin
  write with POLLOUT/POLLERR handling kills the "tool never reads stdin" stall
  (95-171); pipe2(O_CLOEXEC) both ends; argv built pre-fork. Clean.
- **LinuxNotifier without notify-send:** not silent — `Available()` is probed once and
  the miss is logged exactly once via `missing_logged_` (LinuxNotifier.cpp:49-54,
  73-78, 122-128), Notify* returns false, and the daemon keeps running on logs alone;
  dedicated worker thread means a stuck notify-send (5 s cap) cannot stall the engine
  or the listener worker (comment at LinuxHotkeyListener.cpp:691-695 records why the
  hotkey worker never calls it). Clean.
- **SIGHUP reload path (TUI F2):** the handler only sets `sig_atomic_t` flags with
  SA_RESTART (src/main.cpp:763-790); every reload action (config reload, atomic
  setters, UpdateBindings → worker-side re-grab, hotkey retry) runs on the main loop
  (src/main.cpp:1130-1204); TUI side saves atomically then re-verifies daemon identity
  at signal time (src/ui/tui/TuiApp.cpp:52-70, src/os/LinuxPlatform.cpp:286-298).
  Reentrancy-safe end-to-end. Clean.
- **Modifiers after inject:** no unbalanced XTest events — TapKey/TapChord/PasteViaXTest
  always pair press/release, including the Shift chord
  (src/os/LinuxTextInjector.cpp:113-127, 321-324), so the server modifier state is
  never left stuck by us. (Residual, symmetric with the Windows SendInput adapter which
  equally does not lift the user's physically-held chord: a PasteLast injection starts
  while the user may still hold the paste-last chord — the standard PTT flow injects
  only after release, verified in src/core/DictationEngine.cpp:588-617 +
  StreamingDictation.cpp:87-124.)
- **CrashHandler (POSIX):** handler uses only async-signal-safe calls (open/write/close/
  clock_gettime/_exit), explicitly bounded buffers with capacity-passed appends,
  0600 marker, SA_RESETHAND (src/os/CrashHandler.cpp:110-166). Symbolization is
  deliberately absent on Linux (marker carries signal, fsm_state, si_addr only — no
  backtrace/log tail; the Windows filter's richer report is not async-signal-safe
  here). Documented limit, working as designed.
- **LinuxDownloader:** error taxonomy is honest, human-readable and complete for the
  paths it can hit (pin refusal, disk preflight incl. remainder arithmetic, transport
  failure with curl error + http code + .part retention, sha256 mismatch, verified-but-
  rename-failed); resume/416/range-rejection decision table is pure and test-pinned;
  the progress callback is invoked synchronously on Fetch's calling thread from the
  write callback (single-threaded curl easy), so no callback threading hazard exists
  (src/os/LinuxDownloader.cpp:155-216; sole caller src/cli/Mains.cpp:427-441). Clean.
- **DataDir permissions:** `umask(077)` is the first statement of main() across every
  entry point (src/main.cpp:1320-1327); data dir chmod 0700 after create_directories
  (src/os/DataDir.cpp:70-78), seed config 0600 (118), lock file 0600 (SingleInstance),
  crash marker 0600, x-io marker 0644-under-umask. No umask leakage found on any
  Linux product path (AppPaths' mkdir(0755)/XDG-ignoring variant has no production
  callers — ConfigPathWithSeeding is the only path used by daemon/TUI/CLI, and the
  apppaths_test stash covers its interference).
- **FileDialogs on headless:** on Linux `PickModelFile` returns {} unconditionally —
  no zenity/kdialog spawn, so there is no DISPLAY dependency and no hang; the setup
  flow takes a typed path instead (src/os/FileDialogs.cpp:78-82). Clean (the non-Win
  overloads are test-only surface).
- **Wayland claim vs code:** verified — evdev is the only hold-to-talk backend and is
  gated behind `hotkey_evdev_enabled` (src/os/LinuxPlatform.cpp:190-221); the Wayland
  default is the `--trigger` toggle socket feeding PttPress/PttRelease into the same
  engine stream (src/main.cpp:1215-1254), and the injector degrades to clipboard + a
  "Press Ctrl+V" toast with restore skipped on Wayland (src/os/LinuxTextInjector.cpp:
  301-307, 357-374). README wording matches the code.
- **LinuxKeysym tables / WindowStyles stubs:** colliding-VK exclusions and the evdev
  table are internally consistent and test-pinned; WindowStyles is an inert no-op on
  Linux as intended. Clean.
