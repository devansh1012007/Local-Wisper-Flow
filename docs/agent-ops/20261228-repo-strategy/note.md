# RS-1 evidence: platform repo strategy decision (2026-12-28)

Question (owner, 2026-12-28): should Windows and Ubuntu live in separate
repositories?

Deliverable: docs/PLATFORM_REPO_STRATEGY.md (decision record).
Cross-reference added: docs/QUESTIONS.md #12 "Resolved 2026-12-28" note.
Ledger: docs/PROGRESS.md row RS-1.

## Method

- Inventoried the platform split of the tree (which dirs compile where,
  which CMake guards gate them: WIN32/LWF_GUI blocks in CMakeLists.txt,
  src/main.cpp's dual entry).
- Pulled the two prior decision records for context:
  docs/UBUNTU_DECISIONS.md (the port's front-end shape) and QUESTIONS.md
  #12 (the KINK-10 disposition this closes the loop on).
- Compared Option A (two repos + either vendored or extracted core)
  vs Option B (one repo + per-platform guards and per-platform required
  CI legs).
- Root-caused the only real drift incident (KINK-10) to a CI topology
  property (no leg compiled the Windows app), and checked which option
  removes that property.

## Facts checked while writing

- Branch protection required checks (verified via API the same day):
  5 contexts - ubuntu-24.04 core, ubuntu-26.04 core, ubuntu-24.04 TSan,
  windows-2022 MSVC portable core, windows-2022 MSVC GUI app
  (LWF_GUI=ON). strict=true; enforce_admins=true.
- Repo pack size: 268.14 MiB (git count-objects -vH).
- LWF_GUI default OFF; gated `WIN32 AND LWF_GUI` (CMakeLists.txt ~line
  733+); Linux light build never fetches GLFW/imgui.
- Release topology: one `v*` tag -> windows-release + ubuntu-release
  jobs publish both platforms' artifacts.

## Decision

One repository (Option B) + five binding guardrails + recorded revisit
triggers. Formalizes the 2026-12-28 owner direction recorded in the
IB-KINK10 ledger row.

No code changed. Gates: doc-only diff (markdown), G4 hygiene semantics
(tracked files only) respected.
