# W10 build/CI/scripts — post-fix review (2026-12-21)

Scope swept end-to-end: `CMakeLists.txt`, `patches/apply_vendor_patch.cmake`, all 17 `scripts/` files, `.github/workflows/{ci,release,readme-screenshot}.yml`, `.github/dependabot.yml`, `.gitignore`, and the packaging bits referenced by release.yml (no `debian/` dir exists — `git ls-files` shows zero debian/*; the CPack DEB config at CMakeLists.txt:764-843 is the packaging). All shell scripts pass `bash -n` (shellcheck not installed in the sandbox). No file was modified; no fetch/packaging side effects were executed.

## Known-nit confirmation (ps1 Test-Path cache check): exact minimal patch spec

**CONFIRMED.** The divergence is exactly as RV-FR2 recorded it, and it is still open:

- `scripts/fetch_deps.ps1:92-96` — the pre-existing `-full.tar.gz` cache entry is honored on `Test-Path` alone:
  ```powershell
  92: $fullTarball = Join-Path $cache "grpc-$grpcTag-full.tar.gz"
  93: if (Test-Path $fullTarball) {
  94:     Write-Host "have grpc-$grpcTag-full.tar.gz"
  95:     exit 0
  96: }
  ```
  No integrity check of any kind runs on the cached bundle before line 95 short-circuits the script. A truncated/corrupt `grpc-v1.71.0-full.tar.gz` left by an interrupted run is honored forever.

- `scripts/fetch_deps.sh:124-133` — the equivalent path runs a `tar -tzf` structural check first:
  ```sh
  124: if [ -f "$cache/grpc-${GRPC_TAG}-full.tar.gz" ]; then
  127:     if tar -tzf "$cache/grpc-${GRPC_TAG}-full.tar.gz" >/dev/null 2>&1; then
  128:         echo "have grpc-${GRPC_TAG}-full.tar.gz (tar -tzf verified)"
  129:         exit 0
  130:     fi
  131:     echo "discarding corrupt grpc-${GRPC_TAG}-full.tar.gz (tar -tzf failed); rebuilding" >&2
  132:     rm -f "$cache/grpc-${GRPC_TAG}-full.tar.gz"
  133: fi
  ```
  i.e. `.sh` (a) tests existence, (b) validates the bundle is a readable gzip tarball (`tar -tzf` lists the whole stream, so gzip CRC/truncation errors surface and the exit code goes non-zero), (c) honors it with a "verified" message and `exit 0`, else (d) discards it and falls through to the rebuild block (`.sh:135-151`).

Note the `.sh` check is intentionally **structural, not a sha256 check** — the `-full.tar.gz` bundle is built locally by the script itself, so there is no pinned hash for it; the only thing a cache check can and should do is catch truncation/corruption. The `.ps1` patch must match that semantic exactly (do NOT add a hash check — no pin exists).

### Minimal patch spec

**File:** `scripts/fetch_deps.ps1`. **Replace lines 93-96** (the `if (Test-Path $fullTarball)` block) with:

```powershell
if (Test-Path $fullTarball) {
    # R26-1 parity with fetch_deps.sh: existence alone is not trust -
    # validate the cached bundle is a readable gzip tarball before
    # honoring it; discard + rebuild when not.
    $null = tar -tzf $fullTarball
    if ($LASTEXITCODE -eq 0) {
        Write-Host "have grpc-$grpcTag-full.tar.gz (tar -tzf verified)"
        exit 0
    }
    Write-Host "discarding corrupt grpc-$grpcTag-full.tar.gz (tar -tzf failed); rebuilding"
    Remove-Item -Force $fullTarball
}
```

Line 92 (`$fullTarball = ...`) and lines 98-125 (the rebuild block) stay untouched; on failure the flow falls through to the existing rebuild, exactly like `.sh:131-132` → `.sh:135`.

**Windows tar semantics (why this is safe and idiomatic here):**
1. `tar` on the runners and any Windows 10 1803+ box is `C:\Windows\System32\tar.exe` = **bsdtar (libarchive)**; it accepts the same `-tzf` flag set this script already depends on unconditionally at lines 102, 106, 109-110 and 120 — the patch introduces no new platform requirement.
2. bsdtar exits 0 on a fully readable gzip stream and non-zero on corruption/truncation (the gzip CRC is validated because `-t` reads the stream to the end); PowerShell records the native exit code in `$LASTEXITCODE` in both Windows PowerShell 5.1 and PowerShell 7.
3. **Do not add `2>$null`/`2>&1`**: the script sets `$ErrorActionPreference = "Stop"` (fetch_deps.ps1:1), and in WinPS 5.1 a stderr redirect on a failing native command wraps stderr lines in ErrorRecords that become script-terminating under `Stop`. `$null = tar -tzf ...` (stdout assignment, stderr left to console) matches the script's existing unredirected native `tar` calls; on the corrupt path bsdtar's stderr lines are informative, mirroring the `.sh`'s "rebuilding" context.
4. Missing `tar.exe` (pre-1803) would throw `CommandNotFoundException` under `Stop` — a loud abort, same net behavior as `.sh` (missing tar → check fails → rm → rebuild `tar` fails under `set -e`). Neither path fails silently.

CI self-invalidation is already in place — both cache keys hash `scripts/fetch_deps.ps1` (ci.yml:295, release.yml:66) — so the patch is aimed at local dev machines with long-lived `_deps-cache/` (the exact scenario RV-FR2 flagged: FR-2 proved an existence-only check can silently persist a zero-grpc bundle).

## Findings summary

| ID | Sev | Cat | Location | One-line |
|---|---|---|---|---|
| W10-1 | P3 | build | scripts/fetch_deps.ps1:93-96 | Known nit confirmed: `-full.tar.gz` cache accepted on `Test-Path` alone; exact patch spec above |
| W10-2 | P2 | build | .github/workflows/release.yml:109-113 | Production `.deb` job installs 5 of 6 documented build deps — omits `libcurl4-openssl-dev`, so the shipped binary's `model install` may be compiled out |
| W10-3 | P2 | edge | CMakeLists.txt:406,431-441,538-543 | The default Linux full-build fetch path (llama ExternalProject tarball, grpc/whisper/etc. FetchContent clones) resolves mutable tag refs with no hash pin — the exact R26-1 concern, fixed only on the fetch_deps tarball path |
| W10-4 | P3 | build | .github/workflows/ci.yml:12-14 | No `concurrency` group: superseded/duplicate runs (push + pull_request both fire on same-repo PRs) run all three 31-42 min jobs to completion |
| W10-5 | P3 | build | .github/workflows/ci.yml + release.yml (absent) | No `timeout-minutes` on any job (default 360 min vs observed 31-42 min; readme-screenshot.yml:26 sets 180, so the pattern exists) |
| W10-6 | P3 | edge | ci.yml:295, release.yml:66 | Windows cache keys omit `patches/whisper-v1.9.3-ggml-alias.patch` from `hashFiles` — the stale-patched-source mechanism release.yml:115-117 itself documents for the ubuntu key (which hashes it, release.yml:125) |
| W10-7 | P3 | build | ci.yml:38-45 vs 121-125; release.yml:150-154 | G1 warning gate inspects only the light build log; full-only TUs compile with `-Wall -Wextra` completely ungated |
| W10-8 | P3 | edge | scripts/light-gates.sh:75-88; scripts/le-tsan.sh:61-74 | Local mirrors keep the 20 s daemon-state windows that R25-5 widened to 60 s in ci.yml after the documented cold-runner flake (run 50651274956) |
| W10-9 | P3 | nit | ci.yml:160; scripts/le-tsan.sh:40-42 | TSan leg's `-O1` is a no-op: `CMAKE_BUILD_TYPE=RelWithDebInfo` appends `-O2` after `CMAKE_CXX_FLAGS`, so the effective opt is -O2 |
| W10-10 | P3 | doc | scripts/check_hygiene.sh:73 + docs refs | `scripts/gnani_smoke.py` is allowlisted and documented in 4 docs but has never existed in the tree — the S0 smoke instruction is unrunnable |
| W10-11 | P3 | edge | scripts/fetch_models.ps1:100 | Fetches `ggml-base.en.bin` from mutable `resolve/main` although the catalog pins a commit URL for the same file — a moved main permanently breaks this script |
| W10-12 | P3 | edge | scripts/fetch_build_deps.ps1:14-21,27 | Offline FetchContent prefetch has no sha256 manifest (cache accepted on existence+size>0) and uses mutable tag URLs — the D-7 hardening class, outside D-7's stated scope |
| W10-13 | P3 | nit | scripts/build_retry.ps1:65 | Passes `-DLWF_BUILD_GRPC=OFF`, an option that no longer exists in CMakeLists.txt (verified absent); its "offline" reconfigure still clones grpc from the network |
| W10-14 | P3 | ux | .github/workflows/release.yml:203-204 | `gh release create` has no prerelease/latest handling — a `v0.2.0-rc1` tag publishes as a stable, latest release |
| W10-15 | P3 | doc | release.yml:162-185 | No reproducibility controls (no SOURCE_DATE_EPOCH anywhere) — the published SHA256SUMS.txt is a fingerprint of one run, not of the tag |
| W10-16 | P3 | nit | scripts/prepare_full_bundle.ps1:38 | `$($_)` in a `foreach` statement logs an empty field ("[bundle]  already staged…") — `$_` is not bound in `foreach` |

## Detail

### W10-2 — release `.deb` job omits `libcurl4-openssl-dev` (P2, build)
**What:** `.github/workflows/release.yml:109-113` (ubuntu-release "Install platform dependencies") runs `sudo apt-get install -y --no-install-recommends libx11-dev libxtst-dev libxi-dev libncurses-dev libnotify-bin` — no `libcurl4-openssl-dev`. The ci.yml linux legs install the identical set (ci.yml:23-27, 153-157).
**Why:** CMakeLists.txt:207 probes CURL with `find_package(CURL QUIET)`; only `CURL_FOUND` wires `LWF_HAVE_CURL` into the binary (CMakeLists.txt:234-238). Without the dev headers, `LinuxDownloader` compiles to an honest refusal and `model install`/`setup`'s model-download step degrades to manual-copy instructions (docs/UBUNTU_DEPS.md:20, PROGRESS.md P2-2). README.md:53-54, docs/UBUNTU_DEPS.md and scripts/install_ubuntu_deps.sh:114-120 all include the package for full builds, and the `.deb` itself declares `Depends: libcurl4 (>= 7.0)` (CMakeLists.txt:834-835) — so if the runner image does not preinstall the dev package, the production deliverable ships a first-run flow whose "speech model (pinned URL, sha256-verified)" step (README.md:68-70) is compiled out while still depending on the runtime lib.
**Suggested fix:** add `libcurl4-openssl-dev` to the apt list at release.yml:112-113 (and optionally ci.yml:26-27, 156-157 for the full leg), matching install_ubuntu_deps.sh. Verification of current impact: the ubuntu-release configure log must show CMakeLists.txt:209's `libcurl found: model install downloads enabled` — if it shows the :211 "libcurl not found" line, today's `.deb` already ships degraded. (Mechanism is fully verified from the files; whether current runner images preinstall the package is not verifiable from the repo.)
**Confidence:** high on the omission and the compile-time gate; image preinstall state unverified.

### W10-3 — default Linux full-build fetch path still resolves mutable tags, unpinned (P2, edge)
**What:** The Linux legs (ci.yml full phase, release.yml ubuntu-release — the production `.deb`) configure without `GRPC_URL`/`LLAMA_URL` overrides, so: llama comes from `ExternalProject_Add(llama_ext URL https://github.com/ggml-org/llama.cpp/archive/refs/tags/b10603.tar.gz ...)` (CMakeLists.txt:406, 431-441) with **no `URL_HASH`**; grpc is `FetchContent_Declare(... GIT_TAG v1.71.0 GIT_SHALLOW TRUE)` (CMakeLists.txt:538-543) — the tag, not the R26-1 commit; likewise whisper `v1.9.3`, json `v3.12.0`, doctest `v2.4.12`, miniaudio `0.11.25`, glfw `3.4`, imgui `v1.92.9b` (CMakeLists.txt:61-77, 475-505, 669-682).
**Why:** the repo's own R26-1 rationale (fetch_deps.sh:9-16: "GitHub tag refs are mutable - a moved v1.71.0 tag would silently change the fetched tree") applies verbatim to this default path — but R26-1/D-7 hardened only the fetch_deps tarball recipe (used by the Windows legs via `-DGRPC_URL=file://...`, ci.yml:303). A moved `b10603` or `v1.71.0` tag would silently change the engine compiled into the `.deb`, with no hash gate anywhere on the Linux path (the fetch_deps manifests pin hashes only for their own cache artifacts).
**Suggested fix:** minimum: add `URL_HASH SHA256=7a319224...` to the llama `ExternalProject_Add` (CMakeLists.txt:431) using the already-verified pin from fetch_deps.sh:39, and move grpc's default to the pinned commit `4e9357bca1408596663a218c0c608a4c0560a867` (CMakeLists.txt:541). The FetchContent tags (json/doctest/whisper/miniaudio/glfw/imgui) are the same class and can be burned down the same way.
**Confidence:** high (all mechanics read end-to-end; severity is supply-chain posture, judged against the project's own R26-1 bar).

### W10-4 — no concurrency cancellation in ci.yml (P3, build)
**What:** ci.yml:12-14 triggers on both `push` and `pull_request` with no top-level `concurrency:` block (verified absent — only readme-screenshot.yml:19-21 has one).
**Why:** same-repo PR branches fire both events → two full 3-job runs per push; rapid follow-up pushes leave superseded runs (the 31-42 min full leg + windows leg + TSan leg) running to completion on paid runners. README-screenshot's group shows the team knows the pattern.
**Suggested fix:** add `concurrency: { group: ci-${{ github.ref }}, cancel-in-progress: true }` at ci.yml top level (keep it off for release.yml's tag runs if desired).
**Confidence:** high.

### W10-5 — no timeout-minutes on any ci/release job (P3, build)
**What:** zero `timeout-minutes` in ci.yml (all 3 jobs) and release.yml (both jobs); GitHub's default is 360 minutes per job. Observed runtimes are 31-42 min.
**Why:** a hung fetch (the grpc clone/ExternalProject download has no network timeout of its own), a stuck llama build, or a wedged TSan test burns up to 6 h of runner time per job before the default kills it. readme-screenshot.yml:26 sets `timeout-minutes: 180`, so the omission in the busier workflows is drift, not policy.
**Suggested fix:** `timeout-minutes: 90` (≈2× the worst observed leg) per job in ci.yml and release.yml.
**Confidence:** high (absence is verifiable; the margin number is a suggestion).

### W10-6 — Windows cache keys omit the whisper patch (P3, edge)
**What:** ci.yml:295 and release.yml:66 key the `build/_deps` + `_deps-cache` caches on `hashFiles('CMakeLists.txt', 'scripts/fetch_deps.ps1')` only. release.yml's ubuntu-release key (release.yml:125) additionally hashes `patches/whisper-v1.9.3-ggml-alias.patch` with the comment (release.yml:115-117): "The whisper patch is hashed because its FetchContent applies it at populate time - a changed patch with a restored cache would silently skip re-population."
**Why:** that mechanism applies identically to the Windows legs: `LWF_BUILD_FULL` is forced ON at WIN32 (CMakeLists.txt:35-37), configure runs `FetchContent_MakeAvailable(whisper)` with the `PATCH_COMMAND` (CMakeLists.txt:497-505), populating patched whisper into the cached `build/_deps`; a patch-only edit (no CMakeLists change) leaves the key unchanged → the restored `build/_deps` is treated as already populated and the new patch is never applied. The repo has already acknowledged and fixed exactly this for the ubuntu key.
**Suggested fix:** add `'patches/whisper-v1.9.3-ggml-alias.patch'` to the `hashFiles` lists at ci.yml:295 and release.yml:66.
**Confidence:** high.

### W10-7 — G1 warning gate covers only the light build (P3, build)
**What:** the "Check for warnings (G1)" step greps `build.log` from the light configure only (ci.yml:38-45). The full leg's phase-1 output is tee'd but only grepped for the expected ggml closure failure (ci.yml:111-117); phase-2 build output (ci.yml:121-125) is not logged at all; release.yml's package build is likewise ungated (release.yml:150-154). light-gates.sh:5-6 documents G1 as light-only by design.
**Why:** `-Wall -Wextra` (D-1) applies to `local-wisper-flow` and `lwf_proto` too (CMakeLists.txt:164, 570), and those targets compile full-only TUs (src/stt/LocalWhisperProvider.cpp, src/stt/GrpcInferenceProvider.cpp, src/llm/LocalLlamaProvider.cpp, src/audio/*.cpp, CMakeLists.txt:564-578) — a new warning in any of them passes CI green. (MSVC-leg non-enforcement is documented and deliberate — ci.yml:250-255 — but the Linux full build has no such statement.)
**Suggested fix:** tee the phase-2 build (`cmake --build build-full -j4 2>&1 | tee build-full.log`) and run the same `grep -iE "warning:" | grep -v "_deps" | grep -vi "deprecat"` check on it in ci.yml:121-125 and release.yml:150-154 (expected caveat: `lwf_proto`'s generated `.pb.cc` lives in `build-full/generated/`, not `_deps`, so generated-code warnings would need the same deprecat-style carve-out the light gate already uses).
**Confidence:** high.

### W10-8 — local mirrors kept the flaky 20 s daemon windows (P3, edge)
**What:** light-gates.sh:75-88 and le-tsan.sh:61-74 poll for the daemon state/reload lines with `seq 1 100` × `sleep 0.2` = 20 s windows (messages "within 20s", lines 80/88 and 66/74). ci.yml widened both its jobs to `seq 1 300` = 60 s (ci.yml:79-84, 189-194) as R25-5, with the comment "a loaded cold runner missed the old 20s window (run 50651274956, 2026-12-20)" (ci.yml:68-70, 187-188).
**Why:** le-tsan.sh runs the same TSan-slowed daemon (its own header notes the 5-15x slowdown), so it carries the same documented flake; the local light-gates daemon is warm but a loaded dev box hits the same window.
**Suggested fix:** mirror R25-5 — change `seq 1 100` → `seq 1 300` (and the "within 20s" strings) in light-gates.sh:75,80,83,88 and le-tsan.sh:61,66,69,74.
**Confidence:** high.

### W10-9 — TSan `-O1` is dead (P3, nit)
**What:** ci.yml:160 and le-tsan.sh:40-42 configure with `-DCMAKE_BUILD_TYPE=RelWithDebInfo -DCMAKE_CXX_FLAGS="-fsanitize=thread -fPIE -g -O1"`. CMake composes `${CMAKE_CXX_FLAGS} ${CMAKE_CXX_FLAGS_RELWITHDEBINFO}`, and RelWithDebInfo's default appends `-O2 -g -DNDEBUG` — so the final command line ends `-O1 -O2` and the effective optimization is `-O2`, not the `-O1` TSan's docs recommend (the only reason for `-O1` to appear in the flag list at all).
**Why:** impact is performance/stack-quality only (race detection unaffected), but the flag is misleading as written — either the intent is -O1 (then use `-DCMAKE_CXX_FLAGS_RELWITHDEBINFO="-O1 -g"` or a plain build type) or it should be dropped.
**Suggested fix:** at ci.yml:160 / le-tsan.sh:41, either pass `-DCMAKE_CXX_FLAGS_RELWITHDEBINFO="-O1 -g"` or remove the dead `-O1`.
**Confidence:** high (CMake flag composition is documented behavior).

### W10-10 — `scripts/gnani_smoke.py` documented but nonexistent (P3, doc)
**What:** check_hygiene.sh:73 allowlists `scripts/gnani_smoke.py`, and four docs instruct running it: docs/STT_CLOUD.md:76,86 ("python3 scripts/gnani_smoke.py --file tests/data/sample.wav"), :224 (S0 deliverable, commit fd6fe84), docs/MANUAL_TEST_WINDOWS.md:268, docs/QUESTIONS.md:31, docs/PROGRESS.md:163. The file does not exist in the working tree, and `git log --all --follow -- scripts/gnani_smoke.py` is empty — it has never been committed on any ref. (`tests/data/` is also gitignored, .gitignore:11.)
**Why:** the documented S0 smoke check (README.md:189-191 tells users to run it on a machine with a real key) cannot be executed as written; the hygiene allowlist entry is a dead exclusion (harmless to gate correctness, but it documents a tool that isn't there).
**Suggested fix:** either commit the S0 script (and note where tests/data/sample.wav comes from) or fix the four docs + the check_hygiene.sh:73 exclusion to point at the real tool.
**Confidence:** high (file absence verified three ways: ls, git ls-files, git log --all).

### W10-11 — fetch_models.ps1 fetches the pinned model from a moving ref (P3, edge)
**What:** fetch_models.ps1:100 downloads `https://huggingface.co/ggerganov/whisper.cpp/resolve/main/ggml-base.en.bin` — `resolve/main`. The catalog entry for the same file pins `resolve/5359861c739e955e79d9a303bcbc70fb988958b1/ggml-base.en.bin` (models.json, whisper[0].url), and the script verifies the download against that entry's sha256 (R27-5, fetch_models.ps1:43-47, 56, 79-84).
**Why:** if upstream `main` is ever force-moved or the file replaced, this script's hash gate will fail forever (not silently wrong — but unrunnable until someone edits the URL), even though the pinned bytes remain fetchable at the catalog URL. verify_model_hashes.sh:8-9 refuses `resolve/main` in the catalog for exactly this reason ("resolve/main would silently break users when the upstream repo replaces a file").
**Suggested fix:** fetch_models.ps1:100 should use the catalog's pinned URL (resolve/5359861c…/ggml-base.en.bin) — or better, read the URL from `$Catalog` like the sha already is.
**Confidence:** high.

### W10-12 — fetch_build_deps.ps1 has no integrity gate at all (P3, edge)
**What:** the offline FetchContent prefetcher (fetch_build_deps.ps1) downloads six tarballs by mutable tag URLs (lines 15-20: miniaudio 0.11.25, whisper v1.9.3, json v3.12.0, doctest v2.4.12, glfw 3.4, imgui v1.92.9b — `refs/tags/...` archives) and accepts a cache entry on `Test-Path` + `Length -gt 0` alone (line 27); there is no sha256 manifest anywhere in the script. Line 87 also hardcodes `C:\msys64\usr\bin\patch.exe` for the whisper patch (vs. the robust `find_program` in patches/apply_vendor_patch.cmake:24-25).
**Why:** D-7 ("full sha256 dep manifest") was scoped to the 8 fetch_deps artifacts (burndown SUMMARY, D-7 row), so this script escaped the hardening — but it feeds the same build (FETCHCONTENT_SOURCE_DIR_* overrides + manual whisper patch, AGENTS.md:47-57) and is the exact R26-1/D-7 threat class: a moved tag or poisoned cache is accepted on existence alone. It is also the only fetcher left with the "existence-only cache accept" shape (the known nit, W10-1, is the same pattern in a narrower spot).
**Suggested fix:** mirror the fetch_deps.ps1 manifest pattern — pin each tarball's sha256 (computed from a real download), verify cache hits and `.part` downloads before promote, and drop the `C:\msys64` hardcode for a `Get-Command patch.exe`/git fallback.
**Confidence:** high.

### W10-13 — build_retry.ps1 passes a removed CMake option (P3, nit)
**What:** build_retry.ps1:65 passes `-DLWF_BUILD_GRPC=OFF`; `rg LWF_BUILD_GRPC CMakeLists.txt` finds nothing — the option does not exist (the LWF_BUILD_FULL option subsumes the old flag). The same reconfigure (lines 52-67) passes `FETCHCONTENT_SOURCE_DIR_*` overrides for miniaudio/whisper/json/doctest/glfw/imgui and `LLAMA_URL=file://…` but no `GRPC_URL`/`FETCHCONTENT_SOURCE_DIR_GRPC`, so the "offline" retry build still clones grpc from the network via the default `GIT_TAG v1.71.0` path.
**Why:** the flag silently does nothing (CMake stores it as an unused cache entry), so whoever relies on this script's grpc-offline intent gets a network clone; the script is dev-only (not referenced by any workflow or doc outside its own header), which is why nothing caught it.
**Suggested fix:** drop `-DLWF_BUILD_GRPC=OFF` and add `"-DGRPC_URL=file://$RootFwd/_deps-cache/grpc-v1.71.0-full.tar.gz"` (the idiom both CI windows legs use, ci.yml:303), or document the script as needing network for grpc.
**Confidence:** high on the stale option; medium on practical impact (script currently unreferenced by CI).

### W10-14 — no prerelease detection in the release publish (P3, ux)
**What:** release.yml:203-204 runs `gh release create "$TAG" ... --title "Local WisperFlow $TAG" --generate-notes --verify-tag` with no `--prerelease`/`--latest` logic and no tag-pattern discrimination beyond the `v*` trigger (release.yml:41-44).
**Why:** a `v0.2.0-rc1` tag (matches `v*`) publishes as a full, latest-marked release with the production `.deb` attached; users on "latest" would get the RC. The version-drift check (release.yml:176-182) only warns on tag≠PROJECT_VERSION and would happily accept an -rc suffix.
**Suggested fix:** `prerelease_flag=$(gh api ...)`-free one-liner: `case "$TAG" in *-rc*|*-beta*|*-alpha*) pre="--prerelease";; *) pre="--latest";; esac` and pass to `gh release create`.
**Confidence:** high (absence verified; the -rc scenario is hypothetical but the workflow has no guard).

### W10-15 — the .deb is not built reproducibly (P3, doc)
**What:** the packaging step (release.yml:162-185) and the CPack config (CMakeLists.txt:812-842) set no determinism controls — no `SOURCE_DATE_EPOCH`, no deb timestamps normalization — and `sha256sum "${debs[0]}" > SHA256SUMS.txt` (release.yml:183) fingerprints whatever this run produced.
**Why:** re-running the workflow on the same tag (or rebuilding locally) yields different bytes (build-tree mtimes flow into data.tar/control metadata), so the published SHA256SUMS.txt is a record of one run, not a verifiable property of the tag. Not a correctness bug — a reproducibility posture note the release docs make no claim about.
**Suggested fix:** export `SOURCE_DATE_EPOCH` derived from the tag's commit date in the cpack step (CPack/Deb honors it for file mtimes), if reproducible releases become a goal.
**Confidence:** high that no controls exist; medium on the byte-level claim (not empirically re-verified here — no packaging side effects allowed).

### W10-16 — empty log field in prepare_full_bundle.ps1 (P3, nit)
**What:** prepare_full_bundle.ps1:38 — `Write-Host "[bundle] $($_) already staged and verified: $($Model.name)"` inside `foreach ($Model in $Wanted)`: `$_` is not bound in a `foreach` statement, so the line prints "[bundle]  already staged…". The model name is already at the end of the line; the `$($_)` is a leftover.
**Why:** cosmetic logging defect in the staged-file cache-hit path; no functional impact (hash verification and staging are correct — lines 37-47).
**Suggested fix:** delete ` $($_)` from prepare_full_bundle.ps1:38.
**Confidence:** high.

## Verified-clean areas

- **patches/apply_vendor_patch.cmake** — read end-to-end: FATAL on missing PATCH_FILE, skip-if-absent is documented intent, `git apply --check` → `git apply` → `patch --forward --batch` fallback chain with correct result handling; no gaps.
- **check_no_network.sh** — repo-root anchored (R26-3, line 11), explicit per-file allowlists anchored with `^(src/...)`, status accumulation with `exit $status`; no silent-pass path found.
- **check_hygiene.sh** — same status pattern; `--self-test` plants endpoint/include offenders and asserts FAIL, then asserts clean-tree PASS; the only defect is the dead gnani_smoke.py allowlist (W10-10).
- **check_licenses.sh** — models.json validation (https-prefix allowlist, 64-hex fullmatch), NOTICE.md dependency list, self-test restores state on every path (each early-exit `mv`s the .bak back first). Clean.
- **verify_model_hashes.sh** — lint (HF-https + 40-hex commit pin + 64-hex sha + positive size) and full mode (.part resume, sha gate, self-healing re-run); all 4 catalog entries are HF commit-pinned so lint passes today. The subshell `echo bad` marker pattern is sound. Clean. (Latent inconsistency only: check_licenses.sh:63 allows github.com model URLs while this lint allows huggingface.co only — no github.com entries exist, so it cannot fire today.)
- **g3-zig-check.sh (zig 0.17.1 rerunnable claim)** — claim holds: resolution order $ZIG → PATH → `python3 -m ziglang`, `-c -o /dev/null` full-compile rationale documented, verdict fails on any `^src/`-attributed error OR warning (R26-5) and on any non-zero rc; a missing zig exits 2 loudly, never silent. Only softness: the hint at line 34 says `pip install ziglang` without `==0.17.1` (the version line 14 documents as verified), so a future ziglang could drift the evidence. Clean with that caveat.
- **install_ubuntu_deps.sh vs README/docs** — the script is a strict superset of README.md:53-54's list (adds build tools + wl-clipboard/xclip, both documented in UBUNTU_DEPS.md:6-22); no drift between script and its own doc. ONNX/silero pins carry resolution provenance. Clean (the CI-side omission is W10-2, not the script).
- **light-gates.sh / le-tsan.sh gate logic** — G1 `test -s` + grep chain, pipefail on the tee, R26-4 trap kills the smoke daemon, `DAEMON_PID=""` after reaping; only the 20 s windows lag (W10-8).
- **readme-screenshot.yml** — every reference exists: scripts/capture_window.ps1, scripts/fetch_deps.ps1, the README `## Documentation` marker (README.md:224), and capture_window.ps1's default exe path `build/Release/LocalWisperFlow.exe` matches the VS-generator layout + the WIN32 OUTPUT_NAME (CMakeLists.txt:172). It is PARKED (manual-dispatch-only, documented at lines 3-11) — dispatching it today would fail at the GUI build step, which is the documented state, not a drift. It is also the only workflow with concurrency and a timeout.
- **windows leg runner choice** — windows-2022 (ci.yml:281, release.yml:52, readme-screenshot.yml:25) matches README's "MSVC 2022" requirement and the "Visual Studio 17 2022" generator everywhere; consistent, not deprecated.
- **.gitignore** — covers all build dirs (build/, build-linux/, build-full/, build-tsan/, build-tui/, build-light/), `_deps-cache/`, `third_party/`, model weights (*.bin/*.gguf), tsan/report logs; duplicate entries (`build-tsan/` at lines 15+26, `_deps-cache/` at lines 2+19) are harmless.
- **.github/dependabot.yml** — github-actions ecosystem weekly; the workflows' SHA pinning + adjacent `# vX.Y.Z` comments are exactly Dependabot's documented SHA-update convention, so updates will work. pip ecosystem absent — deliberate manual pins per server/requirements.txt's header ("Bump pins deliberately"). Acceptable as designed.
- **CMake flag hygiene (beyond W10-3)** — `-Wall -Wextra` via `lwf_enable_warnings` on all 7 project targets (CMakeLists.txt:160, 164, 341, 396, 400, 570, 736), GNU/Clang only, deps untouched; MSVC exception handling is untouched (CMake's default `/EHsc` remains — nothing disables it); D-6 version templating verified live in source/app.manifest.in:3 and assets/app.rc.in:13-32; the two-phase llama closure dance in CMakeLists.txt:443-473 matches README.md:61-65/90-98 exactly (phase-1 imported stub + "re-run configure" STATUS; phase-2 find_package + plain-`ggml` alias for whisper's documented branch); the lwf-component CPack scoping (CMakeLists.txt:839-841) correctly excludes the FetchContent subprojects' install rules.
- **release.yml tag naming / checksums** — `v*` trigger with `--verify-tag`, exactly-one-.deb guard before publish (R25-2, release.yml:168-175, 196-201), empty-SHA256SUMS guard (line 202), and SHA256SUMS.txt IS published as a release asset (lines 183, 203). The tag-vs-VERSION drift check warns rather than fails — documented intent at lines 176-179.
- **debian/ directory** — does not exist (git ls-files confirms); CPack DEB in CMakeLists is the single packaging source, no drift possible.
