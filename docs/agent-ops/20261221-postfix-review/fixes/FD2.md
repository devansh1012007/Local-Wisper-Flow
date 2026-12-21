# FD2 fix record — X11 trap-guard follow-up (wave B, 2026-12-21)

> Orchestrator note: the FD2 fixer agent completed the code but hit its
> context deadline before writing this report; this record is the
> orchestrator's summary from the landed diff. Deep verification is the
> reviewer wave's job (RV-FD2) — the reviewer has Xvfb available to
> live-check, exactly like RV-FD did.

Scope: new header-only `src/os/X11ErrorTrap.h` (no CMake change needed),
`src/os/ActiveWindow.cpp`, `src/os/LinuxHotkeyListener.cpp`.

| RV-FD nit | Fix (from the diff) |
|---|---|
| N1 dead "null previous -> swallow" branch (XSetErrorHandler returns the default-handler pointer, not null; foreign delegation bottoms out at exit(1)) | the shared guard treats the default-handler pointer as a recorded sentinel; comments now state the default-handler reality honestly instead of pretending a null previous exists |
| N2 non-LIFO trap restore (a re-grab restore inside an open probe trap overthrows the probe handler and leaks GrabErrorHandler) | serialized install/restore (process-wide mutex) + depth/ownership discipline: each TrapGuard layer restores exactly the handler it displaced; outermost restore returns to the true original |
| N3 cross-thread plain globals in the delegate path | bookkeeping is atomic/mutex-guarded |

Per-error RECORDING logic and filtering verdicts are unchanged from 5366b0b
(W04-1..4 semantics preserved); only trap lifecycle management moved onto
the guard. The public class shapes of ActiveWindow/LinuxHotkeyListener are
unchanged (pinned tests unaffected). Integration evidence: full suite
603/603 green, light-gates ALL GREEN (orchestrator run).
