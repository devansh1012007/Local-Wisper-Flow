# FI — docs accuracy cluster, post-fix wave (2026-12-21)

Fixer for cluster FI (docs accuracy) of the 2026-12-21 post-fix review.
Inputs: `reports/W11-docs.md` (W11-1..W11-10), the W07-3 section of
`reports/W07-stt.md` (doc half), the W10-10 section of `reports/W10-build-ci.md`.
Every claim below was re-verified against the code at HEAD before editing.
Docs-only change set (plus the single `scripts/check_hygiene.sh` allowlist
line); no build, no commits.

## Files touched

`CHANGELOG.md`, `RELEASE.md`, `DEPLOYMENT.md`, `SECURITY.md`, `PRIVACY.md`,
`NOTICE.md`, `AGENTS.md`, `CONTRIBUTING.md`, `README.md`,
`docs/RELEASE.md`, `docs/README.md`, `docs/ARCHITECTURE.md`,
`docs/STT_CLOUD.md`, `docs/MANUAL_TEST_WINDOWS.md`, `docs/QUESTIONS.md`,
`docs/UBUNTU_DECISIONS.md`, `scripts/check_hygiene.sh` (line 73 only),
and this report.

## Per-finding record

### W11-1 (P1) — Windows-release claims vs release.yml reality
**Changed**: CHANGELOG.md:6, RELEASE.md:3,12, DEPLOYMENT.md:3-10 (+checklist),
SECURITY.md:43-46 (and a clarifying clause at :64-67), docs/RELEASE.md:3-7,
20-24, 54-88, 104-113.
**What**: All five docs promised Windows installers/portable ZIP/`latest.json`
on tagged releases. Rewritten to the two-job truth: `ubuntu-release` publishes
`local-wisper-flow_<version>_amd64.deb` + a `.deb`-only `SHA256SUMS.txt` via
`gh release create` (not a draft); `windows-release` (windows-2022) only
builds `lwf_tests` and runs `ctest -R lwf-tests`. The Windows zip/installers/
signing/`latest.json` sequence is retained in the docs as a clearly-labeled
"Parked with the Windows GUI (KINK-10)" subsection rather than deleted; the
stale "(windows-latest)" heading is fixed to the two job names (windows-2022 /
ubuntu-24.04). DEPLOYMENT.md now separates "Shipping today" (.deb) from the
parked channels. CONTRIBUTING.md:19 got a one-clause "(currently parked with
the Windows GUI revival, KINK-10)" label on the Windows-packaging pointer
(same waived D-4 procedure, now honestly labeled).
**Code facts**: `.github/workflows/release.yml` header (lines 1-32: "the
production deliverable is the Ubuntu 24.04 .deb"; "The Windows packaging … is
PARKED with the GUI"; "latest.json is not emitted while there is no Windows
app to update"), `ubuntu-release` job (:103-204, cpack -G DEB, SHA256SUMS over
the .deb only at :183, `gh release create` at :203-204), `windows-release`
builds only `lwf_tests` (:80-97). CMakeLists.txt:53 `option(LWF_GUI … OFF)`,
:46-52 "local-wisper-flow does not build on Windows until the revival".

### W11-2 (P2) — stale "Current Linux CI test blocker (2026-12-09)"
**Changed**: DEPLOYMENT.md:23-30 deleted.
**What**: The blocker paragraph (Insights source-scan / layout-token
mismatches) was replaced by a one-line "Historical note (resolved)" and the
"CI must be green before publishing" requirement was folded into the operator
checklist as item 3 (green CI legs before tagging).
**Code facts**: rg over `tests/` finds no reference to `ProgressPill`,
`CategoryRowsFor` or any layout/spacing-token test; the only remaining
`InsightsPage.cpp` references are in `src/ui/pages/InsightsPage.cpp:99,114`,
compiled only under the parked `LWF_GUI` (CMakeLists.txt:615). CI legs are
green (ci.yml three legs; W11 report: suite 540/540).

### W11-3 + W10-10 (P2/P3) — nonexistent `scripts/gnani_smoke.py` + `tests/data/sample.wav`
**Changed**: docs/STT_CLOUD.md:85-103 ("Verify the contract" section),
:90, :144 (S6 wording), :236 (S0 ledger row); README.md:189-192;
docs/MANUAL_TEST_WINDOWS.md:268-272; docs/QUESTIONS.md:28-37 (item 5);
AGENTS.md:26; scripts/check_hygiene.sh:73 (single line).
**What**: Every instruction prescribing `python3 scripts/gnani_smoke.py
--file tests/data/sample.wav` (and the `--dry-run` variant) was replaced with
the runnable substitute: a first live dictation on the Windows build with the
provider key in the environment, checked against the `[stt]` log lines and
the contract headers in `src/stt/cloud/` (the pattern the ElevenLabs/Muse
rows already used). The S0 stage-ledger row now records that the offline
script was lost with the base and the live check is the first real dictation.
`check_hygiene.sh:73` dropped the `| grep -v '^scripts/gnani_smoke\.py'`
carve-out — nothing else in that file changed; the gate and its `--self-test`
pass (verified by running both).
**Code facts**: `scripts/` contains no `gnani_smoke.py` and `tests/data/`
contains only `config_v0.json` (git log --all --follow on the path is empty —
never committed); the providers print `[stt] provider=… request_id=… status=…
error=… bytes=… latency_ms=…` attempt lines (GnaniProvider.cpp:34-40,
MuseProvider.cpp:46-52); cloud STT is wired only in the Windows GUI main
(src/main.cpp:394-450) — the Linux daemon passes `nullptr` as the cloud
provider (src/main.cpp:995), which the new STT_CLOUD text states.
**Residual (out of my one-line scope in that file)**: check_hygiene.sh:75's
failure message still reads "cloud endpoints outside the smoke script:" —
cosmetic, failure-path only; safe to reword whenever that file is next open.

### W11-4 (P2) — "store a key" implies key storage that does not exist
**Changed**: PRIVACY.md:21-22 (both "How to enable" cells), NOTICE.md:45-48.
**What**: "store a key" → "set the provider's key in the environment
(`GNANI_API_KEY` / `ELEVENLABS_API_KEY` / `META_MODEL_API_KEY`)" and
"`OPENROUTER_API_KEY` … (never stored)"; NOTICE.md now says the user "sets its
API key in the environment - the app never stores keys anywhere".
**Code facts**: ConsentGate.cpp:13-15 maps the three providers to those env
vars; OpenRouterContract.h uses `OPENROUTER_API_KEY`; the Cloud UI itself
says the key "is read from the environment and is never written"
(src/ui/MainWindow.cpp:770-772); `ApiKeyStore` has no production caller
(SECURITY.md:26-29 documents this accurately).

### W11-5 (P2) — ARCHITECTURE.md predates the Linux port
**Changed**: docs/ARCHITECTURE.md:3-13 (module map + windows.h rule), :96-113
(build variants, CI, release).
**What**: Module map now names the real layout — src/core (portable logic),
src/os split Windows/Linux adapters, src/ui = parked WIN32 ImGui GUI
(`LWF_GUI`) + src/ui/tui ncurses TUI, src/cli daemon/CLI surface, src/stt
(+ cloud), src/llm, src/audio, src/vad. The "windows.h never appears outside
src/os/*.cpp" rule now lists the actual three exceptions enforced by
check_hygiene.sh:38-48 (src/stt/cloud/WindowsHttpClient.cpp,
src/ui/MainWindow.cpp, src/ui/Overlay.cpp). "local-wisper-flow stub" → the
daemon/CLI/TUI binary with the light engine that refuses to transcribe until
`LWF_BUILD_FULL=ON`. CI paragraph: the three ci.yml legs (ubuntu core+port
incl. the full two-phase build, ubuntu TSan, windows-2022 MSVC
portable-core) — no Windows full job; a Release line documents the Ubuntu
.deb + SHA256SUMS artifact.
**Code facts**: src/os listing (8 Linux* adapter pairs), src/ui/tui/TuiApp.cpp,
src/cli/*; CMakeLists.txt:185-202 compiles the Linux CLI/daemon sources into
`local-wisper-flow` by default; ci.yml jobs `linux-ubuntu-24` (:17),
`tsan-ubuntu-24` (:145), `windows-2022 … MSVC portable core + tests` (:280);
release.yml publishes the .deb.

### W11-6 (P3) — STT_CLOUD.md stale paths, wrong gate, stale combo
**Changed**: docs/STT_CLOUD.md:45-47, 62-64, 78-83, 125-127.
**What**: `WindowsHttpClient` re-pathed from `src/os/` to
`src/stt/cloud/WindowsHttpClient.*` (data-flow step 4); the "Network
allowlist" bullet now attributes the src network-API allowlist to
`scripts/check_no_network.sh` (four files) with check_hygiene.sh described as
the endpoint/OS-header mirror; the shared Configuration key sentence now
names all three provider env vars instead of GNANI only; the Settings > Cloud
provider combo is "local / gnani / elevenlabs / muse" instead of
"(local/gnani today)".
**Code facts**: `WindowsHttpClient.{cpp,h}` live under src/stt/cloud/;
check_no_network.sh:20 allowlists exactly
GrpcInferenceProvider/WindowsDownloader/LinuxDownloader/stt-cloud
WindowsHttpClient; check_hygiene.sh:66 checks endpoint names in src/ and :73
in scripts/+server/; ConsentGate.cpp:13-15; src/ui/MainWindow.cpp:735
`kProviderItems[] = {"local", "gnani", "elevenlabs", "muse"}`.

### W11-7 (P3) — AGENTS.md gate-allowlist drift
**Changed**: AGENTS.md:21-27.
**What**: The check_no_network.sh description now lists the real four-file
allowlist (adds `src/os/LinuxDownloader.*`, re-paths
`src/stt/cloud/WindowsHttpClient.*`) and drops the nonexistent
`scripts/gnani_smoke.py` from the endpoint clause.
**Code facts**: check_no_network.sh:2-4 ("exactly four places") and :20.

### W11-8 (P3) — .deb still listed as a deferred non-goal
**Changed**: docs/UBUNTU_DECISIONS.md:16-22.
**What**: The decision row keeps the historical "Deferred (non-goals)" trail
and adds the resolution: the `.deb` landed and is the production deliverable
(`cpack -G DEB` from a FULL tree, P2-8, see docs/UBUNTU_DEPS.md
"Packaging (P2-8)"; the release workflow's ubuntu-release job publishes it);
AppImage stays a non-goal. The cloud-STT-on-Linux part of the same row was
verified still true and left as-is.
**Code facts**: PROGRESS.md P2-8 row (DONE), UBUNTU_DEPS.md:67-76,
release.yml:103-104 ("ubuntu-release … production .deb");
src/main.cpp:995 (Linux daemon cloud provider = nullptr, degradation logged
at :987-990) — so that half of the row remains accurate.

### W11-9 (P3) — stale docs/ index
**Changed**: docs/README.md (whole file re-swept).
**What**: Current table now indexes everything that exists: added
`RELEASE.md`, `UBUNTU_DECISIONS.md`, `UBUNTU_DEPS.md`, `UBUNTU_PROD_PLAN.md`,
`UBUNTU_PROD_SPEC.md`, `UBUNTU_TEST_MATRIX.md`; ARCHITECTURE row updated to
the module list incl. tui/cli. The absence list no longer claims "no
changelog.md" — it states the changelog is the root `CHANGELOG.md` (linked).
The 2026-11-10 sweep provenance is kept; no new date was invented.
**Code facts**: `docs/` listing (17 .md files incl. five UBUNTU_* + RELEASE.md);
root CHANGELOG.md exists and README.md:246 links it.

### W11-10 (P3) — two wording inaccuracies in PRIVACY/SECURITY
**Changed**: PRIVACY.md:30-33, SECURITY.md:36-40.
**What**: "off by default as a daily automatic check" → "user-initiated
'Check for updates' … no automatic check exists". "three allowlisted seams"
→ "the four allowlisted files the gate itself names (the optional gRPC
inference client, the explicit Windows and Linux model downloaders, and the
cloud STT HTTP client)".
**Code facts**: VersionCheck.h:6 ("manual-check path"), no scheduler/timer
anywhere, no schema key for an auto-check (SettingsStore.cpp:33-92);
SECURITY.md:66-70 already said "manual and inert by design".
check_no_network.sh:2-4 says "exactly four places" and :20 counts four files
(Windows and Linux downloaders separate).

### W07-3 doc half (P2) — ClipSplitter "silence boundaries" claim
**Changed**: docs/STT_CLOUD.md:56-61.
**What**: "splits the audio into at most 29.5 s clips at silence boundaries"
→ "splits the audio into fixed at-most-29.5 s clips (`ClipSplitter` cuts on
exact frame counts - it has no silence detection, so a clip boundary can land
mid-word; the per-clip transcripts are joined with a single space)". Also
fixed in the same file: the Cancellation section's "bounded by
`stt_timeout_ms`" now states the per-provider truth — `stt_timeout_ms` for
Gnani/ElevenLabs, Muse's effective-timeout floor of 10 s + 0.5 s per second
of clip audio capped at 10 minutes (STT_CLOUD.md:110-114), pointing at
`src/stt/cloud/MuseProvider.cpp`.
**Code facts**: ClipSplitter.cpp:5-18 emits fixed `max_clip_ms * sample_rate
/ 1000`-frame slices with zero silence logic (pinned by
gnani_provider_test.cpp:108-120); GnaniProvider.cpp:14-22 joins clip
transcripts with a single space; MuseProvider.cpp:15-34 (R18-2 floor:
`kTimeoutBaseMs 10000 + kTimeoutPerAudioSecondMs 500.0 * audio_seconds`,
capped `kTimeoutMaxMs 600000`, `max(configured, needed)`).

### Extra pass (item 12) — internal links
Checked every file-path reference in the files I own against the tree: all
targets exist (docs/RELEASE.md → scripts/package_windows.ps1,
installer/lwf.iss, .github/workflows/*, source/app.manifest.in;
docs/README.md → design/DESIGN.md, design/mockup.html, ../CHANGELOG.md;
docs/UBUNTU_DECISIONS.md → docs/UBUNTU_DEPS.md; STT_CLOUD/AGENTS → gate
scripts and src paths). No broken link introduced or left behind in the
edited files. CONTRIBUTING.md's Windows-packaging pointer got the parked
label (see W11-1).

## Gates after the change

- `sh scripts/check_hygiene.sh` → hygiene: OK
- `sh scripts/check_hygiene.sh --self-test` → hygiene self-test: OK
- `sh scripts/check_no_network.sh` → no-network: OK
- `sh scripts/check_licenses.sh` → licences: OK (NOTICE.md dependency
  tables untouched)

## Out of scope / not changed

- docs/PROGRESS.md:163-164 and docs/agent-ops/** still mention
  gnani_smoke.py — not editable by this agent (historical records).
- The README Windows-GUI product description + VS2022 two-phase build block
  and MANUAL_TEST_WINDOWS sections A/R: waived D-4 (KINK-10 re-port scope);
  untouched, except the runnable S4-S8 item 3 rewrite required by W11-3.
- check_hygiene.sh:75's cosmetic "outside the smoke script" fail message —
  one-line-per-file constraint; see residual note under W11-3.
- No version numbers or dates were invented; historical sweep/provenance
  dates were preserved.
