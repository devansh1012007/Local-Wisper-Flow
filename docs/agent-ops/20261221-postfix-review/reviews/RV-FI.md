# RV-FI — review of cluster FI (docs accuracy), commit 0bb5a83 (2026-12-21)

Reviewer for the docs-accuracy cluster of the post-fix wave. Read-only; the only
write is this file. Every checklist item was verified against the CURRENT doc
text (HEAD `1ce8c5c`, which contains 0bb5a83 plus four later code-fix commits)
and against the code the docs describe — not against the fixer's claims.

Method: read the full 0bb5a83 diff, then re-opened every touched doc and
re-derived each normative statement from source (workflows, gate scripts,
providers, CMake, main.cpp wiring). Gates re-run during review:
`sh scripts/check_hygiene.sh` → OK, `--self-test` → OK,
`sh scripts/check_no_network.sh` → OK (the single-line allowlist edit did not
break the gate).

Note on line numbers: HEAD moved after the fix (commits 7c679ff..1ce8c5c
touched src/main.cpp and CMakeLists.txt), so a few of the fixer's `main.cpp` /
`CMakeLists.txt` line citations have shifted; the claims themselves were
re-verified at the current lines cited below.

## Per-item verdicts

| Item | Verdict | One-line evidence |
|---|---|---|
| W11-1 | VERIFIED | All five docs now state the two-job release truth that release.yml implements |
| W11-2 | VERIFIED | Blocker paragraph replaced by a dated "resolved" note; cited tests are gone from tests/ |
| W11-3 | VERIFIED | No runnable instruction references gnani_smoke.py / sample.wav anywhere in user docs |
| W11-4 | VERIFIED | "store a key" → env-var wording matches ConsentGate + the unwired ApiKeyStore |
| W11-5 | VERIFIED | Module map, windows.h exceptions, build variants, CI legs and release line all match code |
| W11-6 | VERIFIED | Path/gate/combo/key-sentence fixes all match check_no_network.sh and MainWindow |
| W11-7 | VERIFIED | AGENTS.md allowlist now mirrors the gate's own four-file list; gnani_smoke gone |
| W11-8 | VERIFIED | .deb non-goal row now records the P2-8 resolution; kept cloud-Linux half is still true |
| W11-9 | VERIFIED | docs/README.md indexes every existing doc; changelog absence claim fixed |
| W11-10 | VERIFIED | "daily automatic check" → "no automatic check exists" — true; four-files wording matches the gate |
| W10-10 | VERIFIED | Dead gnani_smoke.py allowlist carve-out dropped; gate + self-test pass |
| W07-3 (doc half) | VERIFIED | Fixed-frame clip wording + Muse timeout floor statement are exactly the code behavior |

## Detail and evidence

### W11-1 (P1) — release-artifact claims vs release.yml
VERIFIED. `.github/workflows/release.yml` at HEAD: header `:3-9` ("production
deliverable is the Ubuntu 24.04 .deb"), `:11-24` (Windows packaging PARKED,
KINK-10; "latest.json is not emitted while there is no Windows app to update");
`ubuntu-release` `:103-204` — apt deps + `LWF_BUILD_FULL=ON` configure `:109-128`,
two-phase build `:136-154`, `ctest` `:156-157`, `cpack -G DEB` `:162-167` with
exactly-one-.deb guard `:170-175`, version-drift warning `:176-182`, `SHA256SUMS`
over the single `.deb` only `:183`, `gh release create ... --generate-notes
--verify-tag` `:203-204` with no `--draft` (published, not a draft);
`windows-release` (windows-2022) builds only `lwf_tests` `:80-84` and runs
`ctest -R lwf-tests` `:97`. Doc-by-doc:
- CHANGELOG.md:6 — "`v*` tag now publishes the Ubuntu 24.04 `.deb` and its
  `SHA256SUMS.txt` ... Windows job is a portable-core MSVC validation leg" — TRUE.
- RELEASE.md:3,12 — same two-job truth; "builds and tests the Ubuntu 24.04
  package" is true (ctest at :156-157 before packaging).
- DEPLOYMENT.md:3,7-9 ("Shipping today: Ubuntu `.deb` ... SHA256SUMS.txt covering
  the `.deb`"), :22 (checklist item 3 names exactly the three ci.yml legs —
  ci.yml:19/147/280-281), :25 (installer-channel checks deferred to the
  KINK-10 return) — all TRUE.
- SECURITY.md:44-46 — "Every tagged release publishes a `SHA256SUMS.txt`
  covering the published `.deb`" — TRUE (release.yml:183,202-204).
- docs/RELEASE.md:54-88 — the six ubuntu-release steps and three windows-release
  steps map 1:1 onto release.yml (verified each); the parked Windows sequence
  correctly cites `scripts/package_windows.ps1` and `installer/lwf.iss`, both of
  which exist; :23-24 ".deb package name ... the release job warns if the tag
  disagrees" — TRUE (release.yml:176-182); :78-80 "the `LWF_GUI` option is off"
  — TRUE (CMakeLists.txt:53).
- CONTRIBUTING.md:19 — parked label added to the Windows-packaging pointer —
  TRUE (CMakeLists.txt:46-54: "does not build on Windows until the revival").

### W11-2 (P2) — stale "Current Linux CI test blocker"
VERIFIED. DEPLOYMENT.md:23-30 (old blocker text) is gone; :29 replaces it with
"resolved" note: "the cited tests were removed from the tree and the suite is
green". Code reality: rg over `tests/` → zero references to `ProgressPill`,
`CategoryRowsFor`, or `InsightsPage` (matches only in `src/ui/pages/
InsightsPage.cpp` + `src/ui/widgets/*`, compiled solely under the parked
`LWF_GUI` — CMakeLists.txt:656-661); no layout/spacing-token test exists. The
"CI must pass before publishing" requirement is preserved as operator-checklist
item 3. Suite green matches the W11 report's own 540/540 evidence.

### W11-3 + W10-10 — phantom `gnani_smoke.py` + `tests/data/sample.wav`
VERIFIED. `scripts/` contains no `gnani_smoke.py` (ls) and `git log --all --
scripts/gnani_smoke.py` is empty; `tests/data/` holds only `config_v0.json`.
All five former prescriptions are now runnable:
- docs/STT_CLOUD.md:85-103 — replaced with the first-live-dictation check;
  :90-92 honestly records that the offline smoke script was lost with the base
  and not rebuilt.
- docs/STT_CLOUD.md:94-95 — "cloud STT is wired only there today - the Linux
  daemon routes every dictation through the local chain" — TRUE: Windows GUI
  wires Gnani/ElevenLabs/Muse providers (src/main.cpp:397-458), the Linux
  daemon constructs `SttRouter(std::move(local_chain), nullptr, ...)` with a
  logged "not available in the Linux daemon yet; using local" warning
  (src/main.cpp:1049-1058).
- docs/STT_CLOUD.md:98-99 — "[stt] log lines (provider, request id, HTTP
  status, error category, byte counts, latency)" — TRUE (LogAttempt:
  GnaniProvider.cpp:34-40, MuseProvider.cpp:46-52).
- docs/STT_CLOUD.md:236 (S0 ledger row) — now states the script was lost and
  the live check is the first real dictation; consistent with
  docs/PROGRESS.md:163-164's historical note (which itself says the script was
  lost — correctly left untouched as an append-only ledger).
- README.md:189-192, docs/MANUAL_TEST_WINDOWS.md:268-272, docs/QUESTIONS.md:28-37
  — all rewritten to the same runnable substitute; verified no remaining
  `gnani_smoke`/`sample.wav` reference anywhere outside docs/PROGRESS.md and
  docs/agent-ops/** (both correctly out of scope as historical records).
- W10-10's gate half: check_hygiene.sh:73 dropped the
  `| grep -v '^scripts/gnani_smoke\.py'` carve-out — single-line edit, nothing
  else in the script changed; `hygiene: OK` and `hygiene self-test: OK`
  re-verified during this review.

### W11-4 (P2) — "store a key" implies nonexistent key storage
VERIFIED. Key persistence grep: `ApiKeyStore` has no production caller (rg src/
→ only its own .cpp/.h plus a comment in DictionaryStore.cpp:504); it matches
SECURITY.md:27-29's accurate "reserved, unwired code". PRIVACY.md:21-22 now
says "set the provider's key in the environment (`GNANI_API_KEY` /
`ELEVENLABS_API_KEY` / `META_MODEL_API_KEY` ...)" and "set
`OPENROUTER_API_KEY` in the environment (never stored)" — TRUE:
src/core/ConsentGate.cpp:13-15 maps the three providers to exactly those env
vars; src/llm/OpenRouterContract.h:10 is `OPENROUTER_API_KEY`; the parked GUI
itself says the key "is read from the environment and is never written"
(src/ui/MainWindow.cpp:769-773). NOTICE.md:45-48 wording matches.

### W11-5 (P2) — ARCHITECTURE.md predates the Linux port
VERIFIED. docs/ARCHITECTURE.md:3-13 module map vs reality:
- "src/os/ ... split Windows ... / Linux (downloader, hotkeys, injection,
  notifier, process)" — TRUE (src/os/ holds 8 Linux* adapter pairs plus the
  Windows adapters).
- "src/ui ... the parked WIN32 GUI, gated behind `LWF_GUI` ... and src/ui/tui/
  the ncurses settings TUI" — TRUE (CMakeLists.txt:53; src/ui/tui/TuiApp.cpp).
- "src/cli/ ... daemon/CLI command surface" — TRUE (src/cli/* wired into
  `local-wisper-flow`, CMakeLists.txt:185-204).
- "`<windows.h>` appears only in `src/os/*.cpp`,
  `src/stt/cloud/WindowsHttpClient.cpp` and the parked GUI sources
  `src/ui/MainWindow.cpp` / `src/ui/Overlay.cpp`" — TRUE: rg 'windows\.h' src/
  finds exactly the src/os/*.cpp files plus those three, which is exactly
  check_hygiene.sh:38-49's allowlist.
- Build variants :98-113 — "Linux default: `lwf_core` + `lwf_tests` + the
  `local-wisper-flow` daemon/CLI/TUI binary (light engine: it refuses to
  transcribe until `LWF_BUILD_FULL=ON`...) + `lwf-bench` + `lwf-cloud-bench`"
  — TRUE: all five targets exist (CMakeLists.txt:159-166, 408-412) and the
  light build's dictation refuses with a logged warning (src/main.cpp:1040-1044);
  "LWF_BUILD_FULL ... forced on Windows" TRUE (CMakeLists.txt:35-37).
- CI paragraph — three legs matching ci.yml: linux-ubuntu-24 (:19),
  tsan-ubuntu-24 (:147), windows-2022 "MSVC portable core + tests" (:280-281).
- Release line — .deb + SHA256SUMS on v* tags + MSVC core-validation job —
  TRUE (release.yml, see W11-1).

### W11-6 (P3) — STT_CLOUD.md stale paths / wrong gate / stale combo
VERIFIED. All four sub-items:
- :62 — `WindowsHttpClient` re-pathed to `src/stt/cloud/WindowsHttpClient.*`
  (file exists there; check_no_network.sh:20 allowlist path agrees).
- :78-83 — Network allowlist now attributed to `scripts/check_no_network.sh`
  with the four-file list and check_hygiene.sh described as the endpoint/
  OS-header mirror — TRUE (check_no_network.sh:20 exactly allowlists
  GrpcInferenceProvider / WindowsDownloader / LinuxDownloader /
  stt/cloud/WindowsHttpClient; check_hygiene.sh:66 mirrors endpoints in src/,
  :73 in scripts/+server/, :38-57 the OS-header rules).
- :45-47 — shared Configuration key sentence now names all three provider env
  vars — TRUE (ConsentGate.cpp:13-15).
- :126 — provider combo "local / gnani / elevenlabs / muse" — TRUE
  (src/ui/MainWindow.cpp:735 `kProviderItems[]`).

### W11-7 (P3) — AGENTS.md gate-allowlist drift
VERIFIED. AGENTS.md:23-27 now lists exactly the four allowlisted files
(adding `src/os/LinuxDownloader.*`, re-pathing `src/stt/cloud/
WindowsHttpClient.*`) and drops the gnani_smoke.py endpoint clause — matches
check_no_network.sh:2-4 ("exactly four places") and :20 verbatim. The
surrounding claims spot-checked: "file-write APIs banned in
src/audio|stt|vad|llm and most of core" matches :36 and :51 (core text-store
allowlist); "cloud endpoint names only in src/stt/cloud/*" matches :31;
"CI runs three legs" matches ci.yml.

### W11-8 (P3) — .deb listed as deferred non-goal
VERIFIED. docs/UBUNTU_DECISIONS.md:16-22 keeps the historical trail and adds
the resolution: ".deb landed and is the production deliverable (`cpack -G DEB`
from a FULL tree, P2-8; see docs/UBUNTU_DEPS.md 'Packaging (P2-8)' ...
ubuntu-release job publishes it); AppImage stays a non-goal." — TRUE:
docs/UBUNTU_DEPS.md:67-76 is the P2-8 packaging section; docs/PROGRESS.md:237
P2-8 DONE; release.yml:103-104 "production .deb"; no AppImage machinery
anywhere in CMakeLists/scripts. The kept cloud-STT-on-Linux half remains TRUE
(src/main.cpp:1049-1058 — nullptr cloud provider, logged degradation).

### W11-9 (P3) — stale docs/ index
VERIFIED. docs/README.md's Current table now indexes every existing doc:
RELEASE.md, the five UBUNTU_* files, plus the pre-existing rows — every
referenced file exists (checked against the docs/ listing, incl.
design/DESIGN.md, design/mockup.html, plans/, agent-ops/). The absence list no
longer claims "no changelog.md": it now says the changelog is the root
CHANGELOG.md (linked, exists) and there is no docs/changelog.md (true). The
2026-11-10 sweep provenance is kept verbatim; the re-sweep note invents no date.

### W11-10 (P3) — wording inaccuracies in PRIVACY/SECURITY
VERIFIED.
- PRIVACY.md:30-32: "off by default as a daily automatic check" → "an
  explicit, user-initiated 'Check for updates' (... no automatic check
  exists)" — the corrected half is TRUE: no scheduler/timer/auto-check anywhere
  (rg for update-check callers → none outside src/core/VersionCheck.* itself;
  VersionCheck.h:6 "manual-check path"; no auto-check schema key in
  SettingsStore.cpp's BuildSchema).
- SECURITY.md:36-40: "three allowlisted seams" → "the four allowlisted files
  the gate itself names (the optional gRPC inference client, the explicit
  Windows and Linux model downloaders, and the cloud STT HTTP client)" — TRUE:
  check_no_network.sh:2-4 says "exactly four places" and :20 counts the four
  files.
- SECURITY.md:64-67 (clarifying clause): "no release publishes `latest.json`
  while the Windows packaging is parked" — TRUE (release.yml publishes only
  the .deb + SHA256SUMS.txt; no latest.json step exists).

### W07-3 (doc half, P2) — ClipSplitter "silence boundaries" claim
VERIFIED. docs/STT_CLOUD.md:56-59 now says: "fixed at-most-29.5 s clips
(`ClipSplitter` cuts on exact frame counts - it has no silence detection, so a
clip boundary can land mid-word; the per-clip transcripts are joined with a
single space)". All TRUE:
- src/stt/cloud/ClipSplitter.cpp:5-18 — fixed `max_clip_ms * sample_rate /
  1000`-frame slices, zero silence logic; pinned by
  tests/gnani_provider_test.cpp:108-120 (1040000 samples → 3 requests).
- GnaniContract.h:23 `kMaxClipMs = 29500` (29.5 s).
- GnaniProvider.cpp:14-22 — `AppendText` joins clip transcripts with a single
  space.
The same-file Cancellation fix (:110-114) is also TRUE: "`stt_timeout_ms` for
Gnani and ElevenLabs, while Muse enforces an effective-timeout floor of 10 s +
0.5 s per second of clip audio (capped at 10 minutes)" — MuseProvider.cpp:22-34
(`kTimeoutBaseMs 10000`, `kTimeoutPerAudioSecondMs 500.0`, `kTimeoutMaxMs
600000`, `max(configured, needed)`); GnaniProvider.cpp:77 and
ElevenLabsProvider.cpp:78 pass the configured `settings_.timeout_ms` straight
through.

## New-nit sweep (edit-introduced / retained in edited regions)

No new false statement was introduced. Four nits found, all inherited or
cosmetic rather than new lies (details so the next editor can burn them down):

1. **Update-check pointers still name a page that no longer exists** —
   PRIVACY.md:31-32 "(Settings > General)" and SECURITY.md:64 "Settings >
   General > Check for updates" (echoed at docs/RELEASE.md:110-111). The manual
   update-check UI was added in 0196b6b and removed by the port rebuild
   (9fd9e5b): the parked GUI's page set is Welcome/Home/Speech/Cloud/Cleanup/
   Privacy/About (MainWindow.cpp:321-339) and `VersionCheck.cpp` has no
   production caller at HEAD. The W11-10-flagged half ("no automatic check
   exists") is fixed and true; the stale "Settings > General" location pointer
   is pre-existing text the edit inherited (the pre-edit wording carried the
   same pointer), so this is a residual, not a regression — but the docs still
   describe an update-check surface that is unwired at HEAD. Recommend a
   follow-up pass wording it as a dormant module (or re-wiring it at the GUI
   revival).
2. **check_hygiene.sh:75 failure message** still reads "cloud endpoints
   outside the smoke script:" — stale phrase now that the smoke-script
   carve-out is gone; failure-path only (cannot fire today: no .py in scripts/
   or server/ carries the endpoints). Acknowledged by the fixer as a residual.
3. **Stage-ledger commit hashes are dead references** — the edited S0 row
   (docs/STT_CLOUD.md:236) keeps `fd6fe84`, which does not resolve in the
   current repo (nor do the other ten ledger hashes — the pre-port history was
   lost with the 9fd9e5b rebuild). Pre-existing pattern across the whole
   table, not introduced by this edit; the row's new prose is accurate.
4. **"(the only file allowed to touch WinHTTP)"** at docs/STT_CLOUD.md:62-63
   is imprecise as an absolute: check_hygiene.sh:51-57 allowlists TWO WinHTTP
   clients (src/os/WindowsDownloader.cpp + src/stt/cloud/WindowsHttpClient.cpp
   — the gate's own message says "outside the two WinHTTP clients"). The fix
   re-pathed the line but kept the pre-existing parenthetical.

Fix-report trivia (no doc impact): FI.md's "docs/ listing (17 .md files)"
counts 16 at docs/ root (+1 if design/DESIGN.md is included); and its
`src/main.cpp:995` / `CMakeLists.txt:615` citations were accurate at fix time
but have shifted at HEAD (now :1058 / :661) — claims themselves remain true.

## Verdict

**APPROVE.** All 12 checklist items (W11-1..10, W10-10, W07-3 doc half) are
genuinely fixed: every corrected statement was independently re-verified
against the code it describes, the hygiene gate (and its self-test) still pass
after the single allowlist-line edit, and the edit introduced no new false
statement. Four nits (1 substantive-but-inherited update-check wording issue,
1 acknowledged cosmetic gate message, 2 pre-existing imprecisions retained in
edited lines) are recorded above for a future pass; none meets the REJECT bar.
