# FD fix report — Linux OS layer cluster (post-fix wave, 2026-12-21)

Agent: FD. Files touched (all within the assigned ownership):
`src/os/ActiveWindow.cpp`, `src/os/LinuxTextInjector.cpp`, `src/os/LinuxHotkeyListener.h`,
`src/os/LinuxHotkeyListener.cpp`, `src/os/LinuxKeysym.cpp`, plus the explicitly permitted
test extension `tests/test_linux_keysym.cpp` (W04-5). Nothing committed; tree left dirty for
the orchestrator. No other agent's file was touched.

**Runtime verification in this sandbox (beyond the static brief):** `Xvfb` + `setxkbmap`
turned out to be available, so the key X11 semantics were verified against a *live* X server
(Xvfb, libX11 1.8.12) with throwaway harnesses kept outside the repo (`/home/z/fd-verify/`):

- `XkbGetState` returns **`Success` (0)** on success — NOT `True` (observed live; gates on
  `!= True` would have broken the typed path — W04-2 check uses `!= Success`).
- `state.locked_mods` live-reads CapsLock (`XkbLockModifiers` → `0x02 == LockMask`).
- CapsLock inversion confirmed end-to-end: a receiver window's `XLookupString` turns plain
  `h` into `H` and `Shift+h` into `h` while LockMask is set — exactly the case corruption
  W04-2 fixes, and the proof that case-inverting the planned letters compensates it.
- `XGetWindowProperty` on a destroyed window: BadWindow(3) reaches the handler
  asynchronously during the round trip, the call returns `1 != Success`, data stays nil,
  and the process survives when the handler returns 0 (W04-1 mechanism).
- **W04-1 before/after on a live server** (harness planted a destroyed window's XID into
  `_NET_ACTIVE_WINDOW`, Xvfb `-noreset`): the pre-fix code (built from `git show HEAD:`)
  printed `X Error of failed request: BadWindow (… X_GetProperty)` and **exited 1**; the
  fixed code returns `FocusedWindowOwner::Unknown` and the process survives.
- Multi-group garble could NOT be demoed here: this Xvfb silently refuses keymap uploads
  (`setxkbmap us,ru` rc=0 but the server map stays single-group), so `XkbLockGroup(1)` is
  a no-op. CI must cover group≠0 with a real two-group session (see W04-2 verification).

Single-TU syntax checks green for all four TUs in every build combination the CMake logic
can produce: `ActiveWindow.cpp` (X11), `LinuxHotkeyListener.cpp` (X11),
`LinuxTextInjector.cpp` (headless / X11 / X11+XTST — the last with a stub XTest header
mirroring the real prototype, since this sandbox has libX11-dev but not libXtst-dev),
`LinuxKeysym.cpp` (pure). The full extended keysym doctest file was built and run:
**8 test cases, 292 assertions, all green** (includes the new W04-5 case).

## W04-1 (P2) — FR-09 focus probe could kill the daemon via Xlib's default error handler

**Root cause** (as reviewed): `ResolveFocusedWindowOwner` runs per dictation on the engine
thread, and the XID it takes from `_NET_ACTIVE_WINDOW` / `XGetInputFocus` can be destroyed
before the `_NET_WM_PID` read names it. Xlib reports that BadWindow *asynchronously through
the process-wide handler*; no handler was installed on this path, and the default handler
prints and calls `exit(1)` — mid-dictation daemon death on the hottest path of the product.

**Fix** — `src/os/ActiveWindow.cpp`:

- `:112-150` — `ProbeErrorHandler` + `ProbeErrorState`: a recording handler installed for
  the probe's own connection; errors on *any other* display are delegated to the handler
  that was installed before the trap (chained via `XSetErrorHandler`'s return), so the
  listener's grab trap (W04-3) still receives its own errors when the traps overlap.
- `:213-215` — `ResolveFocusedWindowOwner` now brackets the whole probe (both
  `XGetWindowProperty` calls and the `XGetInputFocus` fallback) with
  `XSetErrorHandler(&ProbeErrorHandler)`, exactly the listener's proven grab-scoped idiom.
- `:245-247` — `XSync(display, False)` flushes the error trap, then the previous handler is
  restored, then the display is closed.
- `:249-255` — any recorded error (bad window or other) maps to
  `FocusedWindowOwner::Unknown`: the documented best-effort outcome. Injection proceeds,
  the daemon lives on.

**Why this is safe on a real X server:** the trap is installed around a few round trips on
a private, per-call, engine-thread-owned Display; `XSync` guarantees every error the probe
can have caused is dispatched *inside* the trap, before the previous handler is restored —
the same pattern the listener has used since P1-2 for `XGrabKey` bursts. The failure
semantics only ever *widen* the documented `Unknown` outcome; `SameUser`/`OtherUser`
decisions are unchanged (an error means the window is gone, hence unresolvable by
definition). No new thread touches the state (single writer: the engine thread; errors on
foreign displays delegate without writing the flags).

**CI / reviewer runtime verification:** on any X session, close the focused window between
"stop speaking" and "transcript ready" (or plant a destroyed XID in `_NET_ACTIVE_WINDOW`
via `xprop -root -f _NET_ACTIVE_WINDOW 32x -set _NET_ACTIVE_WINDOW <dead XID>`): the daemon
must survive, log nothing fatal, and inject via the best-effort path. The sandbox's
before/after harness (Xvfb `-noreset`) is the exact reproduction: old exit(1), new Unknown.

## W04-2 (P2) — typed injection ignored XKB state: active group and CapsLock

**Root cause** (as reviewed): `InjectViaTyping` resolves keysyms with
`XKeysymToKeycode` (flattened core map over ALL groups) but verifies only group-0 levels,
then taps the keycode; the server and the focused app translate with the *currently locked*
group. With a non-Latin group active every Latin letter garbles silently (verification
passes, glyph is Cyrillic). CapsLock inverts `Shift+letter`, so "Hello world" lands as
"hello world". No XKB state was consulted anywhere (`XkbGetState` absent from src/).

**Fix** — `src/os/LinuxTextInjector.cpp` (`InjectViaTyping`, XTST path):

- `:239-270` — one `XkbGetState(display, XkbUseCoreKbd, &xkb_state)` round trip per
  injection, before the plan is built:
  - query failure → `return false` (Debug log) — the existing `InjectText` caller then
    takes the **existing clipboard paste path** rather than typing blind;
  - `xkb_state.group != 0` → `return false` (Info log: "active keyboard group is not the
    base group; using the clipboard path…") — multi-layout users get the exact text through
    the paste-chord path (`InjectViaClipboard` → xclip/xsel copy + `PasteViaXTest`
    Ctrl+V), which is layout-independent;
  - `xkb_state.locked_mods & LockMask` (CapsLock) → every cased letter of the text is
    case-inverted before planning (`:275-278`): planning `'H'` taps `Shift+h`, which the
    locked CapsLock renders as `'h'` in the target app — the plan compensates exactly the
    server-side inversion.
- `:103-117` — `InvertCaseForCapsLock`: ASCII + Latin-1 case pairs only (skips ×÷, ß, ÿ
  correctly); digits/punctuation/CJK/emoji pass through untouched (stock XKB applies the
  lock only to ALPHABETIC keys).
- `:16` — added `#include <X11/extensions/XKB.h>` for `XkbUseCoreKbd`.

**Why this is safe on a real X server:** the gate runs on the injector's own engine-thread
display with one extra round trip per dictation — negligible next to the transcript that
just ran. The typed path stays byte-identical for the common case (group 0, CapsLock off).
Both new fallbacks land on the *existing, product-shipped* clipboard path, so the worst
case is a different (already supported) injection mechanism, never a new failure mode.
The CapsLock compensation matches the observed server behavior exactly (see verification
above: plain `h` under Lock → `H`; `Shift+h` under Lock → `h`, live-verified through
`XLookupString` in a real receiver window). NumLock is irrelevant to the plan (digits are
resolved to the main-row keysyms, not the keypad), so it is deliberately not consulted.

**CI / reviewer runtime verification:** needs a real session:
1. `setxkbmap us,ru`, switch to the Russian group, dictate English: the log line
   "active keyboard group is not the base group" must appear and the text must arrive via
   the clipboard paste (Ctrl+V synth), correctly spelled.
2. CapsLock on, dictate "Hello World": the typed text must arrive with correct case
   (the sandbox harness already proved the inversion math against the live server).
3. Group 0 + no CapsLock: no new log lines, typed path as before.
4. XKB-less server (if one even has XTest): clipboard fallback + Debug log, not a crash.

## W04-3 (P3) — process-global GrabErrorHandler misattributed and raced cross-display errors

**Root cause** (as reviewed): `XSetErrorHandler` is process-global; while the listener's
worker had `GrabErrorHandler` installed (startup + every re-grab), an async error on the
injector's or probe's display was dispatched to it on the engine thread, misfiled as
`bad_value`/`bad_access` (misleading "re-grab hit BadAccess" errors) and data-raced the
plain-struct flags.

**Fix** — `src/os/LinuxHotkeyListener.cpp`:

- `:47-94` — `GrabErrorHandler` rewritten: records **only** errors on the listener's own
  worker-owned display (`display == g_grab_display`) **and** only the two grab-request
  outcomes (`BadAccess` = chord already owned by another client; `BadValue` = the server
  rejected the grab request); everything else is delegated to the handler saved when the
  trap was installed (`g_grab_previous_handler`, chained from `XSetErrorHandler`'s return;
  null = Xlib default → swallow, never `exit(1)` for another connection's transient
  error). The flags are now `std::atomic<bool>` with a `Reset()`, so the TSan-visible
  write/read race is gone by construction as well.
- `:441-451` (startup grab) and `:511-519` (SIGHUP/TUI re-grab) — the trap is installed
  for the `XGrabKey` burst only and the previous handler is restored immediately after the
  `XSync` flush (the pre-existing scoping, now also setting `g_grab_display`); the
  unchanged BadAccess fail-fast and bad_value warning read the recorded flags as before.

**Why this is safe on a real X server:** with the display guard, an error can only be
recorded when it arrived on the listener's own connection — and errors on that connection
are dispatched on the worker thread during its own `XSync`, so the flags have no
cross-thread writer left. Delegation preserves correct classification in *both* nesting
orders (probe-trap-inside-grab-trap and the reverse): each handler forwards foreign
errors down its saved chain, so W04-1's probe still records its own BadWindow even while
the grab trap is open. The recorded-error semantics for the listener itself are unchanged:
`bad_access` → the documented fail-fast startup error / re-grab error log; `bad_value` →
the "keysym has no keycode on this layout" warning.

**CI / reviewer runtime verification:** hold a dictation ending (probe runs) exactly
while a TUI F2 save triggers a re-grab — the log must NOT show a spurious "hotkey re-grab
hit BadAccess" and must still show the probe's own Unknown/inject path behaving. A probe
BadWindow during the startup grab burst must reach the probe recorder (nested chain), not
the default handler. TSan run of the daemon under hotkey churn should stay clean on
`g_grab_errors`.

## W04-4 (P3) — no-autorepeat fallback dropped the real release after a repeat streak

**Root cause** (as reviewed): on servers where `XkbSetDetectableAutoRepeat` fails, the
keycode-keyed 50ms filter classified *every* KeyRelease within 50ms of the same keycode's
last press as synthetic; each repeat press refreshed the timestamp, so after a hold
through one repeat interval the final *genuine* release was also inside the window and was
dropped — hold-to-talk then recorded to the 30s `max_recording_ms` cap / the 35s
stuck-key guard, on exactly the rare servers the fallback existed for.

**Fix** — per the chosen conservative direction ("always honor release"):

- `src/os/LinuxHotkeyListener.cpp:634-644` — `HandlePendingEvents` no longer drops any
  KeyRelease: the filter call is removed and replaced by the W04-4 rationale comment.
  Every release now reaches the tracker; a spurious early release merely ends that
  dictation (the user re-holds), while a dropped release could hang the capture.
- `src/os/LinuxHotkeyListener.cpp:414-430` — the startup block still calls
  `XkbSetDetectableAutoRepeat` (P0-3 primary fix, unchanged) and its warning now states
  the honest post-W04-4 behavior instead of claiming a filter that no longer runs.
- `src/os/LinuxHotkeyListener.cpp:242-244` — the `detectable_autorepeat` /
  `repeat_filter` worker members are removed (write-only after the change).
- `src/os/LinuxHotkeyListener.h:32-49` — the `X11AutoRepeatFilter` class is **kept
  byte-identical** (its body and semantics are pinned by the four test cases in
  `tests/test_hotkey.cpp:487-520`, which I must not touch); only its class-level comment
  now documents that the daemon no longer applies it and why it stays (pinned pure seam of
  the classic 50ms heuristic so the trade-off stays documented and testable).

**Why this is safe on a real X server:** on every stock server (including Xvfb — verified
live: `XkbSetDetectableAutoRepeat` returns True) the server suppresses fake releases
entirely, so honoring every release is trivially correct and behavior is unchanged
(the old filter was already bypassed there via the `!detectable_autorepeat` guard).
On the rare no-detectable-autorepeat server the trade-off flips from "hold over-records to
the 30s cap every time (always broken)" to "a synthetic release may end the dictation
early (user re-holds)" — the direction the wave chose, and strictly better than a stuck
capture. Documented residual for the reviewer wave: on such servers, after the honored
synthetic release the paired repeat *press* is still delivered; within the 400ms
double-tap window that can re-trigger PTT (and a press-release-press sequence can Toggle
hands-free), i.e. hold-to-talk stays degraded (choppy) rather than hung there. A
lookahead-buffered filter (defer the release until a same-key press does *not* follow)
is the standard robust shape if the reviewer wave wants P0-3 fully restored on that
server class too — it needs a new pinned test seam, so it was left for a follow-up rather
than smuggled in here. Note the initial repeat delay (~660ms per the P0-3 ledger) means
short PTT holds never see a fake release at all.

**CI / reviewer runtime verification:** `tests/test_hotkey.cpp:487-520` still passes
untouched (the pure filter is unchanged). Runtime: on a server WITH detectable
auto-repeat (all normal servers) hold-to-talk must behave exactly as before — one
dictation per hold. On a no-detectable-autorepeat server (synthetic: patch
`XkbSetDetectableAutoRepeat` to return False, or find one): hold the PTT key >1s — the
dictation must end on (possibly early) release and must NOT run to the 30s cap; expect
choppy early endings, never a stuck one.

## W04-5 (P3) — ParseKeysymName threw std::out_of_range instead of returning nullopt

**Root cause** (as reviewed): the `f<number>` branch called `std::stoi` unwrapped; a huge
digit run ("f999999999999999999999") throws `std::out_of_range`, violating the header
contract ("nullopt when not understood") that the `0x` branch already honors. Latent (tests
are the sole consumer today), but the header advertises the parser for user-entered
strings (the TUI hotkey editor seam).

**Fix** — `src/os/LinuxKeysym.cpp:303-320`: the `stoi` is wrapped in the same
try/catch shape as the `0x` branch (out_of_range → falls through to `nullopt`; the
`find_first_not_of` digit precheck already excludes invalid_argument). No behavior change
for any valid input (f1..f24 unchanged, f25+ still nullopt).

**Tests** — `tests/test_linux_keysym.cpp:143-146` (the explicitly permitted extension):
`CHECK_FALSE(ParseKeysymName("f999999999999999999999").has_value())` pins the contract.
Full file built and run in the sandbox: 8 cases / 292 assertions green.

**CI / reviewer verification:** the extended keysym case alone suffices (pure function);
no runtime dependency.

## Deviations and notes for the orchestrator / reviewer wave

1. **W04-4 shape:** the directive said "treat ANY release event as a real release (never
   drop it)" and cited `.h:53-67` (the filter class). The class body is pinned by
   `tests/test_hotkey.cpp` (not my file), so the *class* keeps its exact semantics and the
   daemon-side application was removed instead (`LinuxHotkeyListener.cpp:602-606` region).
   Net behavior is identical to the directive's intent; the residual
   (repeat presses still delivered on no-AR servers) is documented above.
2. **W04-2 XkbGetState return convention:** the directive suggested `XkbGetState` without
   pinning its status convention; live verification showed it returns `Success(0)` on
   success (unlike `XkbSetDetectableAutoRepeat`, which returns `True`). The code checks
   `!= Success` and treats failure as clipboard fallback — the conservative direction.
3. **W04-5 test ownership:** `tests/test_linux_keysym.cpp` was extended (explicitly
   permitted). For the tests cluster (FT): consider adding a W04-4-informed test for the
   *listener-side* release policy (there is no seam for it today — the old seam is the
   now-unapplied pure filter) and a W04-2 seam if one is wanted (group/capslock state is
   read from the live display; a pure "plan under capslock" seam would need the inversion
   helper exposed — it is currently file-local).
4. **XGetWindowProperty return:** live-verified that the error path returns `1 != Success`
   under a returning-0 handler, so the pre-existing `!= Success` check in
   `ReadFirstPropertyItem32` composes correctly with the W04-1 trap (belt) while the
   recorded-flag check is the braces.
5. Sandbox artifacts (throwaway Xvfb harnesses) live under `/home/z/fd-verify/` (outside
   the repo); nothing under the repo was added except the six files listed at the top.
