# FJ — CI workflows + scripts cluster, post-fix wave (2026-12-21)

Fixer for cluster FJ (CI workflows + scripts) of the 2026-12-21 post-fix
review. Input: `reports/W10-build-ci.md` (W10-1..16, with the W10-1 exact
minimal patch spec). Files owned and touched: `.github/workflows/{ci,release,
readme-screenshot}.yml`, `scripts/*` (the 10 files edited below; the other 7
were re-read and needed no change), `CMakeLists.txt` (ONLY the two pinned-name
test registrations), and this report. No commits, no pushes, no network/side-
effecting runs (no fetch, no package build, no configure — a configure would
fetch FetchContent deps over the network).

Parallel-wave notes: FG/FT create `tests/test_fix_fg.cpp` /
`tests/test_fix_ft.cpp` under those pinned names (FT's file already exists in
the working tree); the registrations below are the agreed hand-off.

## Files touched

- `.github/workflows/ci.yml` (W10-2, W10-4, W10-5, W10-6, W10-7, W10-9)
- `.github/workflows/release.yml` (W10-2, W10-4, W10-5, W10-6, W10-7, W10-14, W10-15)
- `.github/workflows/readme-screenshot.yml` (W10-6 only)
- `scripts/fetch_deps.ps1` (W10-1), `scripts/fetch_models.ps1` (W10-11),
  `scripts/fetch_build_deps.ps1` (W10-12), `scripts/build_retry.ps1` (W10-13),
  `scripts/prepare_full_bundle.ps1` (W10-16), `scripts/light-gates.sh` (W10-8),
  `scripts/le-tsan.sh` (W10-8, W10-9)
- `CMakeLists.txt` (REGISTRATION only: two source-list lines at :345-346)

Not touched (verified clean / no finding against them in this wave):
`.github/dependabot.yml` (W10 report: "Acceptable as designed" — weekly
github-actions ecosystem; SHA-pinning convention intact, none of my edits
introduce an unpinned `uses:`), `scripts/{check_licenses,check_hygiene,
check_no_network,verify_model_hashes,g3-zig-check,install_ubuntu_deps}.sh`,
`scripts/{capture_window,capture_baseline,package_windows}.ps1`.

## Per-finding record

### W10-1 (P3, confirmed RV-FR2 residual) — ps1 `-full.tar.gz` cache accepted on `Test-Path` alone
**Root cause**: `scripts/fetch_deps.ps1:93-96` honored the locally-built grpc
bundle on existence alone; the `.sh` twin (`fetch_deps.sh:124-133`) runs a
`tar -tzf` structural check first. The bundle is built locally (no pinned
sha256 exists by design), so the only meaningful check is structural.
**Fix**: `scripts/fetch_deps.ps1:93-104` — applied the report's exact minimal
patch spec verbatim: `$null = tar -tzf $fullTarball`, honor on
`$LASTEXITCODE -eq 0` with the "(tar -tzf verified)" message, else discard +
fall through to the existing rebuild block (lines 106+). No `2>$null`
redirect added (the WinPS 5.1 `$ErrorActionPreference = "Stop"` trap the
report documents at :1); no hash check added (none exists for this artifact).
**Why safe**: byte-exact application of the reviewed spec; CRLF line endings
preserved (125/125 CR lines before, 133/133 after — verified with
`grep -c $'\r'`); no other line of the file changed (`git diff` is the single
hunk). Windows `tar.exe` = bsdtar, the same `-tzf` the script already depends
on at :102,106,109-110,120.

### W10-2 (P2) — release `.deb` job omits `libcurl4-openssl-dev`
**Root cause**: `release.yml`'s ubuntu-release apt list installed 5 of the 6
documented build deps. `CMakeLists.txt:210` `find_package(CURL QUIET)` and
:237-241 only wire `LWF_HAVE_CURL` on `CURL_FOUND`; without the dev headers
`LinuxDownloader` compiles to an honest refusal, so the shipped binary's
`model install` is compiled out while the .deb still declares
`Depends: libcurl4 (>= 7.0)` (CMakeLists.txt:881).
**Fix**: `release.yml:162` — `libcurl4-openssl-dev` appended to the
ubuntu-release apt list (comment at :154-160). Also added to BOTH ci.yml Linux
legs (`ci.yml:44` linux-ubuntu-24, `ci.yml:200` tsan-ubuntu-24) — a deliberate
scope extension, see Deviations: every Linux leg now compiles the identical
surface the .deb ships, so the W10-7 gate (not the release run) is what first
gates the curl-backed downloader code.
**Why safe**: package name matches `scripts/install_ubuntu_deps.sh` and
README's documented list verbatim; plain apt addition; YAML re-parse OK. The
`lwf_tests` copy of `LinuxDownloader.cpp` still compiles WITHOUT
`LWF_HAVE_CURL` (the define is app-target only, CMakeLists.txt:238), so the
test surface is unchanged.

### W10-4 (P3) — no `concurrency` cancellation in ci.yml
**Root cause**: `on: push + pull_request` with no top-level `concurrency`:
superseded runs (rapid follow-up pushes, repeated PR syncs) burn all three
31-42 min jobs to completion.
**Fix**: `ci.yml:22-24` — `concurrency: { group: ci-${{ github.ref }},
cancel-in-progress: true }` (workflow+ref grouping; comment :16-21).
`release.yml:55-57` — added WITHOUT cancel: `group: release-${{ github.ref }}`,
`cancel-in-progress: false` (comment :49-54): a release publication must never
be killed mid-publish; a re-pushed tag queues behind the running publication of
the same ref, distinct tags stay parallel (unchanged behavior).
**Why safe**: native workflow keys (no action pins involved); PyYAML parse of
both files OK with the expected group values; readme-screenshot.yml's existing
block (:19-21) shows the team's known-good pattern.

### W10-5 (P3) — no `timeout-minutes` on any ci/release job
**Root cause**: zero timeouts = 360-min GitHub default vs 31-42 min observed.
**Fix**: `timeout-minutes: 90` on all three ci jobs (`ci.yml:32,186,334`) and
both release jobs (`release.yml:65,126`); readme-screenshot.yml keeps its
existing 180 (:26 — cold-cache full GUI build + capture; no change needed).
**Why safe**: ~2x observed worst case per the report's sizing advice; native
key; YAML re-parse confirms the value on every job.

### W10-6 (P3) — Windows cache keys omit the whisper patch hash
**Root cause**: ci.yml:295 / release.yml:66 keyed `build/_deps` +
`_deps-cache` on `hashFiles('CMakeLists.txt','scripts/fetch_deps.ps1')` only;
the patch is applied at FetchContent populate time, so a patch-only edit left
the key unchanged and a restored cache silently skipped re-population — the
exact mechanism release.yml's ubuntu key documents and already hashes
(release.yml:174, the fixed shape).
**Fix**: `patches/whisper-v1.9.3-ggml-alias.patch` added to the hashFiles lists
at `ci.yml:352` and `release.yml:83`, mirroring the ubuntu key's shape.
Also `readme-screenshot.yml:46` (scope extension, see Deviations — same
mechanism, my file, parked workflow, one-line key change).
**Why safe**: key-string-only change; a hash-key change can only cause a cache
MISS (re-fetch), never a wrong HIT; hashFiles with a 3-pattern list is the
same call shape as release.yml:174; YAML re-parse OK.

### W10-7 (P3) — G1 warning gate covers only the light build
**Root cause**: the "Check for warnings (G1)" step grepped only `build.log`
(light build); the full leg's phase-2 build output was not logged or gated, so
full-only TUs (LocalWhisperProvider, GrpcInferenceProvider, LocalLlamaProvider,
src/audio/*) compiled `-Wall -Wextra` completely ungated.
**Fix**: `ci.yml:138-142` — phase-2 build now tees to `build-full.log`
(existing `shell: bash` gives -eo pipefail so a failed build cannot hide
behind tee); new step "Check for warnings (G1, full build)" at `ci.yml:154-161`
runs the same grep chain with the light gate's `_deps` + `deprecat` carve-outs
plus two full-log-only vendor patterns: `build-full/generated` (protoc
generated .pb.cc — the report's caveat) and `llama-install` (llama's installed
vendor headers). Mirrored in `release.yml:199-219` (scope extension, see
Deviations): the production package build must not be less strict than CI.
Phase 1 stays ungated — it is the llama_ext vendor bootstrap with its own
expected link failure (documented in both step comments).
**Why safe**: (a) the grep chain was simulated locally: a synthetic log with
one warning each in `src/`, `_deps`, `deprecat`, `build-full/generated`,
`llama-install`, `src/cli/` tripped the gate on exactly the two `src/` lines;
a carve-out-only log passed GREEN; (b) empirical evidence the real log is
clean: docs/agent-ops/20261220-final-deb/deb-final-head.txt:418 records
"phase 2 build: OK (log build-full-phase2.log, warnings: 0)" for this exact
build; (c) `test -s` guards the vacuous pass; (d) bash -n OK on all 39 bash
run blocks extracted from the two workflows.

### W10-8 (P3) — local mirrors keep the flaky 20s daemon windows
**Root cause**: light-gates.sh and le-tsan.sh still polled
`seq 1 100` x 0.2s = 20s, while ci.yml widened both its jobs to 300 x 0.2s =
60s as R25-5 after the documented cold-runner flake (run 50651274956).
**Fix**: `light-gates.sh:77,82,85,90` and `le-tsan.sh:71,76,79,84` —
`seq 1 300`, "within 60s" messages, with a short comment citing R25-5 (and
le-tsan's TSan 5-15x slowdown note).
**Why safe**: pure constant change mirroring the already-proven ci.yml values;
`bash -n` OK on both files; gate logic (kill -0 liveness checks, state/reload
accept lines, trap) untouched.

### W10-9 (P3) — TSan `-O1` is a no-op
**Root cause**: `-DCMAKE_CXX_FLAGS="-fsanitize=thread -fPIE -g -O1"` with
`CMAKE_BUILD_TYPE=RelWithDebInfo`: CMake composes `${CMAKE_CXX_FLAGS}` BEFORE
`${CMAKE_CXX_FLAGS_RELWITHDEBINFO}`, and RelWithDebInfo's default
`-O2 -g -DNDEBUG` appended after it, so the effective opt was -O2.
**Fix**: `ci.yml:210` and `le-tsan.sh:46-49` — the dead `-O1` removed from
`CMAKE_CXX_FLAGS` and the optimization placed in
`-DCMAKE_CXX_FLAGS_RELWITHDEBINFO="-O1 -g -DNDEBUG"` (keeps the default's
`-g -DNDEBUG` semantics; only the opt level changes).
**Why safe**: verified empirically with a throwaway CMake project under the
sandbox's cmake 4.5.1 — flags.make with the OLD shape reads
`-fPIE -g -O1 -O2 -g -DNDEBUG` (effective -O2, confirming the root cause);
with the NEW shape `-fPIE -g -O1 -g -DNDEBUG` (effective -O1). bash -n OK;
YAML re-parse shows the run line intact.

### W10-11 (P3) — fetch_models.ps1 fetches base.en from a moving ref
**Root cause**: `fetch_models.ps1:100` hardcoded
`.../whisper.cpp/resolve/main/ggml-base.en.bin` although models.json pins the
commit URL for the same file
(`resolve/5359861c739e955e79d9a303bcbc70fb988958b1/ggml-base.en.bin`,
models.json whisper[0].url) — a moved main breaks the script's own sha256
gate forever while the pinned bytes stay fetchable.
**Fix**: `fetch_models.ps1:100-107` — the URL is now read from the catalog
entry via the existing `Get-CatalogEntry` (same lookup the sha256 already
uses), falling back to the old resolve/main URL only when no catalog entry
exists. The Phi-4 GGUF fetch (:109-111) is untouched — it has no catalog entry
(no pinned URL exists to prefer) and the comment already says so.
**Why safe**: mirrors verify_model_hashes.sh full mode (downloads the catalog
URL, verifies the catalog sha); `Get-CatalogEntry 'ggml-base.en.bin'` matches
models.json whisper[0] by name (verified against models.json contents);
PowerShell `if/else` assignment is valid in WinPS 5.1+; only the URL source
changed, the retry/sha256 machinery is untouched.

### W10-12 (P3) — fetch_build_deps.ps1 has no integrity gate at all
**Root cause**: cache entries accepted on `Test-Path` + `Length -gt 0` and
`.part` files promoted on curl exit code alone; six mutable-tag URLs with no
sha256 manifest (D-7 was scoped to the fetch_deps artifacts, so this script
escaped the hardening).
**Fix**: `scripts/fetch_build_deps.ps1` — (1) new `Test-Tarball` helper
(:36-44): `tar.exe -tzf` structural check (reads the full gzip stream, so
truncation/gzip-CRC corruption exits non-zero; bsdtar on Windows — the same
`-tzf` the script's extract step already uses at :96); no stderr redirect
(the fetch_deps.ps1 WinPS 5.1 note). (2) cache accept (:50-57) now requires
length>0 AND a verified tarball, else discards + re-fetches (self-healing,
same shape as fetch_deps.ps1's `Fetch`). (3) `.part` promotion (:68-78) now
verifies the downloaded bytes BEFORE `Move-Item` promotes them, else deletes
the `.part` and continues the retry loop.
**Waived (with reason)**: the full sha256 manifest for the six tarballs and
the report's secondary nit (the `C:\msys64\usr\bin\patch.exe` hardcode at
:120). A manifest requires hashes "computed from a real download, never
estimated" (the repo's own AGENTS.md rule, restated in fetch_deps.ps1's
manifest comment) — computing them needs a network download, which this
session is prohibited from performing, and no hash for any of the six
tarballs exists anywhere in the repo (rg for the tag/version strings finds
none). Fabricated pins would be worse than no pins. The gap + exact follow-up
(how to build the manifest) is documented in the script header comment
(:14-23). The patch.exe hardcode is outside the task's scoped lines (14-27),
is a known-good path on the one dev box that uses this dev-only script
(referenced by no workflow), and a tool-resolution rewrite is PowerShell I
cannot execute-test here — recorded as follow-up instead of shipping an
untested branch. Note the mutable-tag URLs themselves (miniaudio/whisper/
json/doctest/glfw/imgui refs/tags archives) are now the LAST unpinned fetch
class; the W10-3-class burn-down (CMakeLists FetchContent tags) covers the
same vendor set on the build side.

### W10-13 (P3) — build_retry.ps1 passes a removed CMake option
**Root cause**: `-DLWF_BUILD_GRPC=OFF` — `rg LWF_BUILD_GRPC CMakeLists.txt`
finds nothing (the option was subsumed by `LWF_BUILD_FULL`; an unknown -D is
silently cached and ignored), and the "offline" reconfigure still cloned grpc
from the network via its default GIT_TAG path.
**Fix**: `scripts/build_retry.ps1:58-66` — the stale flag removed;
`"-DGRPC_URL=file://$RootFwd/_deps-cache/grpc-v1.71.0-full.tar.gz"` added
(the idiom both CI windows legs use, ci.yml:360 / release.yml:91), with a
comment noting the prerequisite (scripts/fetch_deps.ps1 builds that tarball).
**Why safe**: `GRPC_URL` verified to exist as the documented override
(CMakeLists.txt:552-556, consumed at :567-573 `if(GRPC_URL) FetchContent
URL=${GRPC_URL}`); on a build dir not configured full, the var is simply an
unused cache entry (same as the pre-existing FETCHCONTENT_SOURCE_DIR_*
overrides). If the tarball is missing, configure fails loudly at the
FetchContent download instead of silently cloning — the correct offline
behavior. Only array-literal lines changed (comments inside a PowerShell
`@()` literal are legal); nothing else in the script touched.

### W10-14 (P3) — no prerelease handling in `gh release create`
**Root cause**: `gh release create "$TAG" ... --generate-notes --verify-tag`
with no `--prerelease`/`--latest` logic — a `v0.2.0-rc1` tag (matches the
`v*` trigger) would publish as a stable, latest-marked release.
**Fix**: `release.yml:268-279` — `case "$TAG" in *-rc*|*-beta*|*-alpha*)`
publishes with `--prerelease` (a prerelease is never "latest"); all other
tags are explicitly marked `--latest`. An `echo` records the chosen flags.
**Why safe**: the case logic was simulated for v0.2.0 / v0.2.0-rc1 /
v0.2.0-beta2 / v0.2.0-alpha.1 / v1.0.0 → --latest/--prerelease/--prerelease/
--prerelease/--latest; `release_flags` is always populated (case has a
default arm) so `set -u` cannot trip; gh accepts both flags on `release
create`; bash -n OK. (The task text's `--prerelase=true` spelling is a typo;
`--prerelease` is the correct documented gh flag with identical semantics.)

### W10-15 (P3/doc) — no SOURCE_DATE_EPOCH reproducibility anchor
**Root cause**: the packaging step and CPack config set no determinism
controls; re-running the workflow on the same tag yielded different .deb
bytes, so SHA256SUMS.txt fingerprinted one run, not the tag.
**Fix**: `release.yml:141-149` — a step right after checkout derives
`SOURCE_DATE_EPOCH` from the tagged commit's committer date
(`git log -1 --pretty=%ct`, validated non-empty/positive) and exports it via
`$GITHUB_ENV`, so every later step (configure, both build phases, cpack,
sha256sum) runs with it. Honesty contract in the step comment (:130-140):
**covered** — gcc expands `__DATE__`/`__TIME__` from SOURCE_DATE_EPOCH during
the build, and CPack's DEB generator clamps the archive/file mtimes to it;
**not covered** — the ELF bytes themselves (no `-ffile-prefix-map`/build-path
normalization, vendored build flags), so byte-identical .debs across machines
are NOT claimed and SHA256SUMS.txt remains a per-run fingerprint until those
land. Not applied to windows-release (that job publishes no artifacts —
validation only; its only upload is a failure-diagnostic log).
**Why safe**: additive env export; the guard makes a missing value a loud
error instead of exporting garbage; actions/checkout's default shallow clone
of the tag still answers `git log -1`; bash -n OK; YAML re-parse OK.

### W10-16 (P3) — unbound `$($_)` in prepare_full_bundle.ps1
**Root cause**: `:38` interpolated `$($_)` inside a `foreach ($Model in ...)`
statement — `$_` is not bound there, so the line logged an empty field.
**Fix**: `scripts/prepare_full_bundle.ps1:37-43` — the `$($_)` (and its
trailing space) removed; a short comment records why. The model name at the
end of the line (already correct) stays.
**Why safe**: log-line-only change on the cache-hit path; hash verification
and staging (:44-49) untouched.

### REGISTRATION — CMakeLists.txt
**Fix**: `CMakeLists.txt:340-346` — `tests/test_fix_fg.cpp` and
`tests/test_fix_ft.cpp` appended to the `add_executable(lwf_tests ...)`
source list (unconditional block — the Linux-only `target_sources` block at
:365+ was deliberately NOT used, per the register-unconditionally
instruction), with a comment mirroring the FH precedent (:379-380 pattern for
test_fix_fb/test_fix_fc). Two source-list lines + comment only; no other
CMakeLists line touched.
**Why safe**: a plain source-list append inside an existing
`add_executable()` call cannot change parse structure (no parens/quotes
introduced; comment lines are legal in CMake argument lists); pattern-
identical to the 40+ sibling entries. A full configure was NOT run (it
fetches FetchContent deps over the network — prohibited), so compilation of
the two files is deferred to FG/FT's own gates; both agents were instructed
the windows-2022 leg also builds lwf_tests, so the files must stay portable.

## Explicitly not fixed by FJ (with reasons)

- **W10-3** (default-path fetch pins) — already fixed by an earlier wave in
  this same series (commit 7c679ff "llama+grpc fetch pins (URL_HASH/commit)"):
  llama `URL_HASH SHA256=7a319224...` at CMakeLists.txt:431-439 and grpc
  cloned by commit `4e9357bca...` at :576-581. Verified present; no action.
  The remaining FetchContent tags (json/doctest/miniaudio/glfw/imgui) are the
  same class but are outside my 2-line CMakeLists scope for this wave —
  follow-up for the W10-3 owner.
- **W10-10** (gnani_smoke.py references) — already fixed by FI in this wave
  (fixes/FI.md W11-3+W10-10): the check_hygiene.sh:73 allowlist carve-out is
  gone (verified: current :73 has no gnani exclusion) and the doc references
  were rewritten. The lone residual is docs/PROGRESS.md:163 — PROGRESS.md is
  docs-cluster territory (FI's scope note excludes PROGRESS), not an FJ file.
- **readme-screenshot.yml W10-4/W10-5** — already has concurrency
  (group: lwf-readme-screenshot, cancel-in-progress: false, :19-21) and
  timeout-minutes: 180 (:26). No change needed (kept 180 per the task).

## Verification evidence (all read-only, no side effects)

1. `bash -n` — all 9 shell scripts in scripts/ pass (incl. the two edited);
   additionally all 39 bash `run:` blocks extracted from ci.yml/release.yml
   were individually `bash -n`-checked (python+PyYAML extraction). PASS.
2. YAML lint (shellcheck/yamllint/actionlint not installed in the sandbox;
   PyYAML 6.0.3 `safe_load` used as the yaml-lint equivalent) — all three
   workflows + dependabot.yml parse; structure inspection confirms:
   ci concurrency {group: ci-${{ github.ref }}, cancel-in-progress: true};
   release concurrency {group: release-${{ github.ref }}, cancel-in-progress:
   false}; timeout-minutes 90/90/90 (ci), 90/90 (release), 180 (screenshot).
   (The `on:` key parsing as boolean True is the known YAML 1.1/PyYAML
   artifact, not a defect.)
3. G1 full-gate grep chain simulated on synthetic logs (real src/ warnings
   trip; _deps/deprecat/generated/llama-install carve-outs pass; empty log
   trips `test -s`). See W10-7.
4. CMake flag-composition probe (throwaway project in /tmp, sandbox cmake
   4.5.1, deleted after): OLD TSan shape composes to `-O1 -O2` (effective
   -O2); NEW shape composes to a single `-O1`. See W10-9.
5. Prerelease case logic simulated for 5 tag shapes. See W10-14.
6. Byte-level check of edited .ps1 files via `od -c` (a display artifact
   renders the literal `[have]` as `ave]` in some tool outputs — the actual
   bytes on disk are correct; same artifact reproduces on the untouched
   HEAD version of the same line).
7. Line endings: fetch_deps.ps1 stays uniformly CRLF (133/133); every other
   edited file stays uniformly LF (0 CR lines).
8. Repo gates still green after edits: `sh scripts/check_hygiene.sh` →
   "hygiene: OK"; `sh scripts/check_no_network.sh` → "no-network: OK".
9. No new `uses:` introduced anywhere — every edit is a native workflow key
   (concurrency, timeout-minutes) or a bash/pwsh step using tools already
   used in these files (git, gh, cmake, ctest, cpack, grep, sha256sum,
   tar.exe). The SHA-pinning convention is untouched.

## Deviations from the literal task scope (all extensions within FJ-owned files)

1. **W10-2 applied to ci.yml's two Linux legs as well** (task named only the
   .deb job). Reason: surface parity — with the package only in release.yml,
   the release build would be the FIRST to compile the curl-backed downloader
   path, ungated by any CI leg; with parity, the ci G1 gates the exact code
   the .deb ships. The W10 report itself lists ci.yml:26-27,156-157 as the
   suggested (optional) companion sites.
2. **W10-7 mirrored into release.yml** (task named ci.yml; the report's
   suggested fix covers release.yml:150-154 too). Reason: the production
   package build should not be less strict than CI; with the W10-2 parity
   both builds compile the same surface, so a warning class CI rejects also
   fails the release before publish (and any tag that passed CI will pass
   this gate — the same runner image, same apt set, same code).
3. **W10-6 applied to readme-screenshot.yml's key** (not in the task's named
   lines). Reason: identical stale-patched-source mechanism in an FJ-owned
   file; key-only change can only cause a re-fetch, never a wrong hit; the
   workflow is parked so there is no CI-behavior risk today.
4. **W10-9 knob choice**: `CMAKE_CXX_FLAGS_RELWITHDEBINFO="-O1 -g -DNDEBUG"`
   rather than dropping -O1 entirely — keeps every other default-config
   semantic (NDEBUG as before), changes only the optimization level, and is
   empirically verified (evidence item 4).
5. **W10-14 flag spelling**: used gh's documented `--prerelease` /
   `--latest` (the task's `--prerelase=true` is a typo; semantics identical).
