# Platform repo strategy: one repository for Windows and Ubuntu, or two?

Decision record (2026-12-28). Question raised by the owner after the
KINK-10 compile revival: now that `LWF_GUI=ON` compiles the Windows app
and `local-wisper-flow` ships the Ubuntu `.deb`, should the two
platforms live in ONE repository or in SEPARATE Windows/Ubuntu repos?

This doc is the analysis behind the standing decision. It supersedes
nothing — it formalizes the direction already taken on 2026-12-28
("keep BOTH platforms in ONE repo - the combined-codebase decision",
PROGRESS.md row IB-KINK10) and records what would have to change to
revisit it.

## TL;DR

**One repository.** The product is one engine with two platform
front-ends sharing ~90% of its code; the one failure this project ever
had with platform rot (KINK-10) happened precisely because the Windows
tree stopped being compiled by CI — and the revival's structural fix
was making BOTH platforms required checks of the SAME repo. Splitting
the repos would move the Windows code out of sight of the core again
and re-create the drift risk the revival just closed. Splitting only
becomes right if the two apps stop sharing the core, stop releasing
together, or stop having one owner.

## What the two platforms actually share (the inventory)

| Layer | Windows surface | Linux surface | Shared? |
|---|---|---|---|
| `src/core` (FSM, DictationEngine, SettingsStore, TextPipeline, stores: dictionary/snippets/history/stats/transforms, UiBus) | compiled | compiled | **identical source, both MSVC + g++** |
| `src/stt` (LocalWhisperProvider, SttRouter, cloud providers, RetryingTransport) | compiled | compiled | identical |
| `src/audio` (MiniaudioCapture, MicPreview) | compiled | compiled | identical |
| `src/vad` (SileroVadProvider) | `LWF_HAVE_VAD` | `LWF_HAVE_VAD` | identical |
| `src/llm` (LocalLlamaProvider, DictationCleanup) | compiled | compiled (LWF_BUILD_FULL) | identical |
| `src/cli` (doctor, model tool) | compiled | compiled | identical |
| `src/os` | Windows adapters (hook, tray, injector, overlay deps) | Linux adapters (X11/evdev, notifier, injector) | per-platform files, one dir |
| `src/ui` (MainWindow, pages, theme, widgets) | `WIN32 AND LWF_GUI` | not compiled on Linux | Windows-only |
| `src/ui/tui` (ncurses) | not compiled on Windows | compiled | Linux-only |
| `src/main.cpp` | `_WIN32` GUI entry + bridge | `--daemon`/TUI entry | one file, guarded |
| Packaging | portable zip + Inno installers (`release.yml` windows-release) | `.deb` via cpack (`release.yml` ubuntu-release) | one workflow, one `v*` tag |

The engine behavior the two front-ends expose — routing, consent,
dictionary enforcement, snippet expansion, history retention, stats —
is THE SAME CODE. A `docs/STT_CLOUD.md` contract change or a
`HistoryStore` schema change is by construction a cross-platform
change; there is no Windows-only or Ubuntu-only behavior layer to
split a repo around.

## Option A: separate Windows repo and Ubuntu repo

Shape: `local-wisper-flow-win` (app + Windows adapters) and
`local-wisper-flow-linux` (daemon + TUI), with the shared core either
vendored into both or extracted into a third `lwf-core` library repo
consumed as a submodule/subversion-pinned dependency.

Pros (all real but small):

- Platform-native tooling without CMake guards (no `WIN32`/`LWF_GUI`
  blocks; each repo configures only its own sources).
- Independent release cadence per platform — a Windows release does not
  require touching the Linux repo and vice versa.
- Smaller checkouts for single-platform contributors (this repo's pack
  is 268 MiB — noticeable, not painful).

Cons (structural, and one of them is fatal):

- **The core forks or the core becomes a dependency the apps track.**
  Either every core fix must be manually propagated to the other repo,
  or both apps pin a versioned `lwf-core` and drift between pins.
  Both are exactly the mechanism that produced KINK-10: the Windows GUI
  tree rotted because core changes landed while nobody compiled the
  Windows side. A split makes that rot INSTITUTIONAL instead of
  accidental — the Windows repo would pin core rev N while the Ubuntu
  repo is at rev N+30, and the "14 removed store APIs" class of break
  becomes a routine cross-repo migration instead of a CI failure.
- One owner, two pipelines: two CI setups, two PR queues, two ledgers,
  two issue trackers to triage per report ("is this the Windows app or
  the core it pinned?").
- Shared contracts (cloud STT consent, history JSONL schema, settings
  schema) live in one repo but are consumed by both — schema changes
  become cross-repo coordination with no single CI run that proves both
  sides agree.
- One `v*` tag can no longer ship both platforms from one commit;
  release provenance (the SHA256SUMS/latest.json + .deb from the same
  tag) splits into two release events to correlate.

## Option B: one repository with per-platform guards (status quo post-revival)

Shape: this repository. Platform code is guarded
(`WIN32 AND LWF_GUI` compiles the GUI sources only on Windows; Linux
compiles the TUI; `src/os` picks adapters per platform), and the
branch-protection required checks are FIVE: ubuntu-24.04 core, ubuntu
26.04 core, ubuntu TSan, **windows-2022 MSVC portable core + tests**,
**windows-2022 MSVC GUI app (LWF_GUI=ON)**.

Pros:

- **A core change that breaks Windows cannot land.** This is the exact
  structural fix for the KINK-10 class of rot: both platforms compile on
  every PR that touches the core, in the same run, before merge.
  (Previously the Windows leg validated only the portable core, which
  is how `src/ui` drifted for a month unnoticed.)
- One history, one ledger, one issue tracker, one release tag — the
  `.deb`, the Windows zip/installers and both SHA256SUMS come from the
  same `v*` commit with the same suite green.
- Cross-platform semantics stay honest by construction: STT_CLOUD.md
  recipes, store schema and settings schema changes are one PR whose
  five legs prove both consumers.
- Single-owner overhead: one CI file to maintain, one PROGRESS.md.

Cons (mitigations in the guardrails below):

- Every PR pays for both platforms' CI (~5 legs, tens of minutes on the
  Windows runner). Accepted: correctness over wall-clock; the legs are
  parallel.
- Contributors building only one platform still fetch and configure one
  shared tree. Mitigated: the light build (no `LWF_BUILD_FULL`, no
  `LWF_GUI`) is the portable core only; Linux never fetches
  imgui/GLFW, Windows never installs ncurses/X11.
- CMake platform guards and the `LWF_GUI` gate are permanent complexity.
  Contained: the guards live in a handful of `if()` blocks and in
  `src/main.cpp`'s dual entry, both already stable.
- Windows-facing TUs need a compile proxy on a Linux box
  (`scripts/g3-zig-check.sh`, zig `x86_64-windows-gnu`) for fast local
  iteration. Already in place and used by the revival.

## The decisive evidence: how KINK-10 happened, and what actually fixed it

1. Nov-Dec 2026: the Ubuntu port reworked core APIs the Windows GUI
   consumed. The windows-2022 CI leg had been re-scoped to the PORTABLE
   CORE, so nothing compiled `src/ui`. The GUI accumulated 14 removed
   APIs + 12 main.cpp errors invisibly; `LocalWisperFlow.exe` could not
   build at HEAD (PROGRESS.md KINK-10 row, QUESTIONS.md #12).
2. The revival did not "move Windows elsewhere" — it ported the pages
   onto the current core, restored the bridge, and ADDED a fifth
   required check that compiles the whole Windows app on every PR.
   Rot prevention is a property of the CI topology, not of the repo
   count.

A split would have made the same repair HARDER: the Windows repo's
pages would pin a core rev, and porting them onto the moved core would
be a cross-repo migration with no shared test suite to hold both sides.

## Decision

**Keep one repository (Option B).** Formalizes the 2026-12-28 owner
direction ("keep BOTH platforms in ONE repo"). The Windows app and the
Ubuntu daemon are two front-ends of one engine, released from one tag,
verified by one five-leg CI.

## Guardrails that make the single repo work (binding)

1. Branch protection keeps all five required checks, including
   `windows-2022 (MSVC GUI app, LWF_GUI=ON)`. Never re-scope a Windows
   leg to the portable core only — that re-opens KINK-10.
2. `LWF_GUI` stays OFF by default on Linux (no GLFW/imgui fetch there);
   it stays a Windows-only option. Platform sources stay in their
   guarded blocks; no `#ifdef` sprinkled into `src/core`.
3. Windows-facing edits get the local compile proxy
   (`scripts/g3-zig-check.sh`) plus the MSVC legs on the PR — both
   platforms' proof rides every PR that touches shared code.
4. One `v*` tag publishes both platforms' artifacts from one commit
   (`release.yml` windows-release + ubuntu-release).
5. Runtime/visual claims stay platform-honest: G-W ("no Windows box")
   limits what the Windows legs can claim — compile/link and the test
   suite, not visual verification; the Linux release line keeps its own
   verified status.

## Revisit triggers (recorded, not expected)

- The two front-ends diverge into different products (different
  feature sets, owners, or roadmaps) such that "shared core" stops
  being ~90% of both.
- The core is extracted to serve unrelated third-party consumers — then
  a `lwf-core` library repo with versioned releases replaces this
  question with a normal dependency-management one.
- A second maintainer takes over exactly one platform with write access
  only there.
- Repo size or checkout cost becomes a measured problem (today: 268 MiB
  pack — noise).

## References

- `docs/PROGRESS.md` rows KINK-10 and IB-KINK10 (drift inventory; the
  2026-12-28 revival and its one-repo scope note).
- `docs/QUESTIONS.md` #12 (the standing KINK-10 disposition this doc's
  decision operationalizes).
- `docs/UBUNTU_DECISIONS.md` (the platform decisions the port made —
  D1/D2 define the Linux front-end shape this doc assumes).
- `.github/workflows/ci.yml` (the five required legs),
  `.github/workflows/release.yml` (the two per-platform release jobs).
