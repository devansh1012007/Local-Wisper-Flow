# QUESTIONS

Open questions for Devansh. Each entry names the task, the question, and the
evidence gathered so far.

1. G3 zig type-check: this Linux box has no zig binary and no network access to
   the zig release mirror used previously. Every task touching `src/os/*.cpp`,
   `src/ui/*.cpp` or the `_WIN32` branch of `main.cpp` records G3 as pending.
   Options: install zig here, or run `zig c++ -fsyntax-only -target
   x86_64-windows-gnu -Isrc <file>` on a machine that has it.

2. D8 model hashes: model URLs and SHA-256 values in `models.json` must be copied
   from the real model pages, never invented. Unverified entries ship with
   `"sha256": ""` and the UI shows an amber "unverified file" warning.
   Needed from Devansh: confirmation of the exact ggml whisper model and Qwen2.5
   1.5B Instruct Q4_K_M gguf URLs he wants bundled in the onboarding list.

3. B2 Start-menu suppression: the unassigned-VK trick between Win down/up needs a
   real Windows keyboard to confirm. Manual checklist item, cannot be verified here.

4. F2 history purge: the dependency tarballs were removed from the index
   (git rm --cached) but their blobs remain in git history, so a fresh clone
   still downloads ~179 MB of old objects. Rewriting history needs
   `git filter-repo` and a force-push and must be a manual decision:
   wanted or not? Until then, clones pay the size; the working tree and CI
   do not need the tarballs (scripts/fetch_deps.sh|.ps1 rebuild them).

5. S0/S4/S7/S8 live verification: the sandbox cannot reach api.vachana.ai,
   api.elevenlabs.io or api.meta.ai, so every cloud provider is unit-tested
   with fakes only. Needed from Devansh on a Windows machine with real keys:
   run the Windows build + ctest, then a first live dictation per provider
   (gnani, elevenlabs, muse) with the provider key set, checking the [stt]
   log lines and the live response handling against the provider contracts in
   src/stt/cloud/ (adjust them if the live shape differs), following the
   S4/S5-S8 checklist in docs/MANUAL_TEST_WINDOWS.md.
   Until then cloud mode should be treated as contract-verified, not
   integration-verified.

6. Provider pricing for the cost model: lwf-cloud-bench models
   `cost = audio_hours x price_per_hour` and ships with the one verified
   constant (Muse Voice Transcribe $0.18/h, vendor page 2026-11-04). Gnani and
   ElevenLabs prices are not modeled; if Devansh wants all three compared in
   docs/BENCHMARKS.md, supply the current per-hour prices from the vendor
   pages.

7. G3 zig type-check of the Windows sources stays pending on this box (no
   zig, no Windows): the Linux-port commits touch no Windows sources except
   the shared SettingsStore schema (additive) and the ONNX block in CMake
   (adds SileroVadProvider.cpp + onnxruntime link to the app target on both
   platforms — worth a Windows build check when merging, since the snapshot
   main never compiled SileroVadProvider into the app). The Windows main in
   this snapshot also never calls engine.Start() (the Linux daemon does);
   verify against the operator's newer main before merging.

8. P1-14 ci.yml push blocked (RESOLVED 2026-12-19): the blocker was the
   session PAT lacking the `workflow` scope ("refusing to allow a Personal
   Access Token to create or update workflow"), re-tested 2026-12-02 and
   2026-12-19. Resolution: Devansh provided a PAT with the `workflow` scope
   (2026-12-19); the combined workflow change - P1-14 (pipefail via
   `shell: bash`, `test -s build.log` before the G1 grep, poll-with-deadline
   daemon smoke), the P0-1 follow-up (the smoke accepts the honest state
   line - "daemon ready" OR "daemon degraded" per FR-12), UP-B4 (the full
   leg becomes two-phase like the Windows release pipeline: phase 1 tolerates
   only the expected ggml-closure link failure, phase 2 re-configures +
   builds + ctests), and the TSan CI leg (tsan-ubuntu-24 job) - was applied
   to .github/workflows/ci.yml and pushed to linux/ubuntu-24.04(-prod) the
   same day. Local validations that were the proof of record until then:
   docs/agent-ops/20261201-ubuntu-prod-l0/ (poll-smoke vs the real binary),
   docs/agent-ops/20261202-ubuntu-prod-ld/tsan-clean.txt (suite 0-race),
   docs/agent-ops/20261219-ubuntu-prod-m4/full-build.txt (two-phase full
   build). Remaining from this entry's original scope: nothing - the
   ONNX/VAD full-leg additions (P1-15/UP-N8) landed as tree changes with the
   vad-selftest entry self-skipping (exit 77) when models are absent, and
   the windows-2022 CI leg stays deferred to merge time per UP-B2/QUESTIONS
   #9.

9. UP-B2 Windows release chain restore (decision recorded): the branch's C01
   CMake rewrite was based on a pre-branding main snapshot and silently
   dropped the whole Windows release chain from CMakeLists.txt, not just the
   two target properties the plan named: OUTPUT_NAME LocalWisperFlow,
   WIN32_EXECUTABLE TRUE (LWF_CONSOLE option), the LocalWisperFlow.rc generation
   (assets/app.rc.in -> build/LocalWisperFlow.rc + enable_language(RC) + target
   sources), the MinGW static-link block (-static -static-libgcc
   -static-libstdc++), NOMINMAX, and ten WIN32 target sources (FileDialogs +
   pages/* + widgets/*) that main's MainWindow build requires. Decision:
   restore all of it verbatim from origin/main (= the merge-base version;
   main has not touched CMakeLists.txt since), rather than adapting
   release.yml/package_windows.ps1/lwf.iss to a renamed console binary.
   windows-2022 CI leg: LANDED 2026-12-19 (kink 5) - ci.yml gains a
   windows-2022 job mirroring the release.yml windows-release shape
   (fetch_deps.ps1 pins, VS 2022, llama_ext phase-1, phase-2 re-configure +
   full-app build, ctest -C Release) plus the portable gates (G4 hygiene,
   privacy, smoke banner). The MSVC warning inventory is reported, not
   enforced; G-W stays "pending: no Windows box in this environment" per
   AGENTS.md. Evidence:
   docs/agent-ops/20261201-ubuntu-prod-l0/upb2-gates.txt (light build
   green after the restore, LocalWisperFlow.rc generated) and
   upb2-cmakelists-diff-vs-main.patch (remaining diffs = deliberate Linux-port
   restructures + the known UP-N7/D-9 orphan-test gap only).

10. P1-7 ONNX Runtime pin (RESOLVED 2026-12-19): the installer verifies a
   pinned SHA-256 before extracting the ONNX Runtime tarball and refuses an
   unpinned download. The pin was empty because microsoft/onnxruntime
   publishes no checksum for v1.20.1 (no release entry in the releases API,
   searched 2026-12-01) and the old build sandbox could not reach
   github.com/microsoft/* at all (network-level 404, verified 2026-12-01).
   Closed by downloading
   https://github.com/microsoft/onnxruntime/releases/download/v1.20.1/onnxruntime-linux-x64-1.20.1.tgz
   in the (now unblocked) build sandbox on 2026-12-19 and hashing it:
   `67db4dc1561f1e3fd42e619575c82c601ef89849afc7ea85a003abbac1a1a105`
   (6,191,581 bytes; VERSION_NUMBER=1.20.1; GIT_COMMIT_ID
   5c1b7ccbff7e5141c1da7a9d963d660e5741c319). Pasted into
   ONNXRUNTIME_SHA256 in scripts/install_ubuntu_deps.sh; provenance recorded
   in docs/UBUNTU_DEPS.md. The installer's download+verify+extract path now
   runs green (evidence: docs/agent-ops/20261219-ubuntu-prod-m4/kink1-ort-pin.txt).

11. D-8 default PTT binding (RESOLVED 2026-12-02, lane LB with P1-1): with modifier
   synthesis landed, chords like Ctrl+Win actually work on X11, so the CODE
   default stays "Ctrl+Win" (HotkeyBinding.cpp unchanged) per the plan's
   preferred option. The shipped repo config.json already overrides it with
   hotkey_code:165 (= Right Alt), which matches the spec 3.3 first-run
   recommendation, so both surfaces are now honest: code default = functional
   chord, shipped config = recommended single key. config.json handling was
   deliberately not touched (packaging hygiene is another lane's file set).

12. Windows studio-GUI revival (consolidated owner note, 2026-12-20): the
   KINK-10 deferral recorded in docs/PROGRESS.md is the standing decision -
   the WIN32 GUI tree (MainWindow, pages, widgets, theme) consumes core
   APIs the Ubuntu port reworked away (full inventory: the KINK-10 row +
   docs/agent-ops/20261219-ubuntu-prod-m4/kink9-msvc-drift-inventory.log),
   so LocalWisperFlow.exe cannot compile at HEAD; reviving it is real
   Windows product work that no Linux box can verify, and it was scoped out
   (pre-approved). The windows-2022 CI leg therefore validates the PORTABLE
   CORE (MSVC configure + lwf_tests + ctest + G4 + privacy - first-ever
   MSVC validation, green run 50531122602). When a Windows box is
   available: work the KINK-10 inventory, then scripts/g3-zig-check.sh
   green + the windows-2022 leg green define "done" for the revival. G-W
   stays "pending: no Windows box" until then. Nothing is blocked on this
   for the Linux release: the .deb, daemon, TUI and CLI surfaces are fully
   verified without it. Resolved 2026-12-28: the revival landed at the
   compile+link level (PROGRESS.md IB-KINK10, ci.yml's windows-gui leg),
   and the owner follow-up question - separate Windows/Ubuntu repos? - is
   answered by docs/PLATFORM_REPO_STRATEGY.md: ONE repository, with the
   five required CI legs (both platforms) as the standing guardrail.

13. The two FINAL-REV for-the-record nits (owner disposition, 2026-12-22):
    R-FINAL-005 (rail focus-restore mouse-click clear) is explicitly
    "no change needed; noted for the record", and R-FINAL-006 (idle-poll
    geometry duplicates DrawBadge with int truncation) recommends a shared
    badge-geometry helper. Both findings describe src/ui code as it exists
    on the UNMERGED fix/gui-typography-dpi branch. Verified 2026-12-22 on
    linux/ubuntu-24.04: no g_last_applied* style gate exists
    (ThemePalette.cpp applies unconditionally, no gate globals) and there
    is no idle-poll dot-rect recompute (the only glfwGetWindowSize in src
    is MainWindow.cpp:130; Overlay.cpp computes the dot rect once per
    DrawBadge from ImGui DisplaySize float math). Disposition: nothing to
    fix on this branch; the shared-helper recommendation travels with the
    typography-dpi branch if it is ever revived, and entry 12 (KINK-10)
    already scopes the whole WIN32 ImGui tree out of the Linux release
    line. The Windows GUI redesign proceeds as a web front-end
    (gui/: HTML + CSS + TypeScript, 20-theme engine, WebView2 bridge
    contract) that is independent of the frozen ImGui tree; see
    docs/design/WEB_GUI.md. That line landed through PR #17 plus a
    post-PR-17 review and fix wave (docs/agent-ops/20261222-web-gui/
    W5-REVIEW.md; the fix addendum lives in docs/design/WEB_GUI.md §8).
