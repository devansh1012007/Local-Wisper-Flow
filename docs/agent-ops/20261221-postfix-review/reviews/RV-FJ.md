# RV-FJ — review of cluster FJ (CI workflows + scripts), commit 6f163de (2026-12-21)

Reviewer for the CI/scripts cluster of the post-fix wave. Read-only; the only
write is this file. Every checklist item was verified against the CURRENT tree
(HEAD `6f163de`) and re-derived from the code the fixes claim to touch — not
from the fixer's claims. No configure/build/fetch was run (a configure would
fetch FetchContent deps over the network); all probes below are static or
throwaway-in-/tmp only.

Method: full `git show 6f163de` diff read; then re-opened every touched file
at HEAD; cross-checked the W10 report's exact patch spec for W10-1 at byte
level; re-ran the read-only gates the fixer claimed plus independent probes
(Python/PyYAML parse of all 4 YAMLs, `bash -n` on the 9 scripts AND on all
39 bash `run:` blocks extracted from the workflows, G1 grep-chain simulation
on synthetic logs under `bash -e`, prerelease case simulation for 7 tag
shapes, CMake flag-composition probe on a throwaway /tmp project, byte-level
hex audit of the ps1 cache-hit messages).

## Per-item verdicts

| Item | Verdict | One-line evidence |
|---|---|---|
| W10-1 | VERIFIED | Applied block is BYTE-EXACT vs the report's spec; CRLF 133/133 preserved; no `2>$null`; `ErrorActionPreference=Stop` untouched; rebuild fall-through byte-identical |
| W10-2 | VERIFIED | `libcurl4-openssl-dev` in release.yml:162 + both ci.yml Linux legs (:44, :200); name matches CMake's own message/install_ubuntu_deps.sh/README; `Depends: libcurl4` consistent |
| W10-4 | VERIFIED | ci.yml `ci-${{ github.ref }}` + `cancel-in-progress: true` (:22-24); release.yml `release-${{ github.ref }}` + `false` (:55-57) — reasoning sound |
| W10-5 | VERIFIED | `timeout-minutes: 90` on all 3 ci jobs + both release jobs; screenshot keeps 180; sane vs 31-42 min observed |
| W10-6 | VERIFIED | Patch hash added to both windows keys (ci.yml:352, release.yml:83) and screenshot (:46); key-only change, can only MISS not wrong-HIT |
| W10-7 | VERIFIED | Phase-2 tee'd to build-full.log + new G1 full gate in ci.yml (:154-161) and release.yml (:212-219); grep chain simulated — trips on src/ warnings, carve-outs pass |
| W10-8 | VERIFIED | Both local mirrors now `seq 1 300` / "within 60s", matching ci.yml's R25-5 (300×0.2s); gate logic untouched |
| W10-9 | VERIFIED | `-DCMAKE_CXX_FLAGS_RELWITHDEBINFO="-O1 -g -DNDEBUG"` (correct spelling; NDEBUG/-g preserved); composition re-verified empirically: old → `-O1 -O2` (dead), new → single `-O1` |
| W10-11 | VERIFIED | base.en URL now read from the catalog via Get-CatalogEntry (matches models.json whisper[0] pinned commit URL), resolve/main only as no-entry fallback; mirrors verify_model_hashes.sh full mode |
| W10-12 | VERIFIED (with sound, documented waiver) | Test-Tarball gate on cache hits AND `.part` promotion; manifest waiver factual (no hash for the six tarballs exists anywhere in the repo — re-grepped) |
| W10-13 | VERIFIED | `-DLWF_BUILD_GRPC=OFF` gone (option absent from CMakeLists); `GRPC_URL=file://…` override matches CMakeLists:553/:568-574 and the CI windows-leg idiom |
| W10-14 | VERIFIED | case `*-rc*\|*-beta*\|*-alpha*` → `--prerelease`, default `--latest`; simulated for 7 tag shapes; default arm keeps `set -u` safe; gh flag spellings correct |
| W10-15 | VERIFIED | SOURCE_DATE_EPOCH from `git log -1 --pretty=%ct`, guarded, exported via `$GITHUB_ENV` before configure/builds/cpack; consumers confirmed (CPack DEB honors it since CMake 3.13 — repo min 3.16; gcc `__DATE__/__TIME__`); non-claims honest |
| W10-16 | VERIFIED | `$($_)` deleted from the cache-hit log line; hash verification/staging untouched |
| W10-3 (waived-as-done) | CORRECT | llama `URL_HASH SHA256=7a319224…` (CMakeLists:445, default-URL only) + grpc commit pin (:586) added by 7c679ff — earlier wave, present at HEAD |
| W10-10 (waived-as-done) | CORRECT | gnani allowlist gone from check_hygiene.sh; STT_CLOUD/MANUAL_TEST_WINDOWS/QUESTIONS/README clean; lone residual PROGRESS.md:163 is a historical "was lost and is not rebuilt" note, not a runnable instruction (docs-cluster territory) |
| REGISTRATION | VERIFIED | CMakeLists diff is exactly the 5-line comment + `tests/test_fix_fg.cpp` + `tests/test_fix_ft.cpp` inside `add_executable(lwf_tests …)`; both files tracked (added by ac3875e / 3269d4d); comment pattern matches the FA/FH precedent |
| NEW-NIT SWEEP | CLEAN | 4 YAMLs parse (PyYAML; `on:`→True is the known 1.1 artifact); 39 bash run blocks `bash -n` OK; zero `uses:` lines touched; no steps removed (27→28, 14→16, 9→9); g3 "all 7" matches FILES (7) and the b9792a0 injector deletion |

## Detail and evidence

### W10-1 — the exact patch spec
Applied block (fetch_deps.ps1:93-104) compared byte-for-byte against the
report's spec block: **identical** (Python string equality on the CRLF-normalized
lines). `grep -c $'\r'` = 133/133 lines (parent 125/125) and `file` reports
"ASCII text, with CRLF line terminators" — CRLF integrity preserved including
the new lines. No `2>$null`/`2>&1` anywhere in the block; line 1
(`$ErrorActionPreference = "Stop"`) untouched; lines 1-92 byte-identical to
the parent; the tail (old[96:] == new[104:]) is byte-identical — the
"building grpc-…full.tar.gz" rebuild fall-through is intact, and the
discard+fall-through path mirrors fetch_deps.sh:131-132 → :135 exactly as
spec'd. The script's existing unredirected `tar` calls (:110-128) already
depend on bsdtar `-tzf`, so no new platform requirement is introduced.

### W10-2 — package and .deb consistency
`libcurl4-openssl-dev` appended to the apt lists at release.yml:162 (the .deb
job) and ci.yml:44/:200 (both Linux legs — the disclosed scope extension; the
W10 report itself listed ci.yml:26-27,156-157 as the optional companion
sites). The name is the one CMakeLists' own degradation message names
(:215), and matches install_ubuntu_deps.sh:118, README.md:54,
UBUNTU_DEPS.md:20 verbatim. CMake side: `find_package(CURL QUIET)` (:210) →
`CURL_FOUND` gates `LWF_HAVE_CURL` on the app target only (:237-241);
lwf_tests compiles LinuxDownloader WITHOUT the define (documented at
:362-364), so the test surface is unchanged by the addition. The `.deb`'s
`Depends: libcurl4 (>= 7.0)` (:881-888) stays consistent: the dev package
installed at build time provides the headers; the runtime dependency is
declared against the corresponding libcurl4 runtime.

### W10-4/5/6/7 — workflow hardening
- **concurrency**: ci.yml :22-24 `group: ci-${{ github.ref }}`,
  `cancel-in-progress: true`; release.yml :55-57 same grouping with `false`.
  The no-cancel reasoning on release is sound: `gh release create` killed
  mid-publish leaves a half-created release that the workflow side cannot
  recover; a re-pushed tag queues (safe), distinct tags stay parallel.
- **timeouts**: PyYAML dump confirms `timeout-minutes: 90` on every ci.yml and
  release.yml job, 180 kept on the parked screenshot workflow — ~2x the
  31-42 min observed worst case, per the report's sizing advice.
- **cache keys**: `patches/whisper-v1.9.3-ggml-alias.patch` added to the
  hashFiles lists at ci.yml:352, release.yml:83 (and screenshot :46, disclosed
  extension in an FJ-owned parked workflow). Key-string-only change — can only
  cause a re-fetch, never a wrong HIT.
- **G1 full gate**: phase-2 build tee'd (existing `shell: bash` = `-eo
  pipefail`, so a failed build cannot hide behind tee); new step runs
  `test -s` + the light gate's chain plus `build-full/generated` (protoc .pb.cc —
  matches `GEN_DIR = ${CMAKE_BINARY_DIR}/generated`, CMakeLists:592) and
  `llama-install` (matches `LLAMA_INSTALL`, :426). Simulated under `bash -e`
  end-to-end: a synthetic log with one warning each in src/, _deps, deprecat,
  generated, llama-install trips the gate on exactly the two src/ lines; a
  carve-out-only log passes; a missing/empty log fails `test -s` (no vacuous
  pass). Mirror in release.yml is byte-identical logic.

### W10-8/9 — local mirrors and TSan
- Both light-gates.sh (:75-90) and le-tsan.sh (:68-84) now poll
  `seq 1 300` × 0.2s with "within 60s" messages — identical to ci.yml's
  post-R25-5 windows (:96-109, :239-252). Kill-liveness checks, state/reload
  greps and the trap are untouched (`bash -n` OK).
- TSan: the dead `-O1` is gone from `CMAKE_CXX_FLAGS` and the opt level moved
  to `CMAKE_CXX_FLAGS_RELWITHDEBINFO="-O1 -g -DNDEBUG"` (correct variable
  spelling) in both ci.yml:210 and le-tsan.sh:46-49. Independently re-verified
  with a throwaway CMake project (no network): OLD shape composes
  `-fPIE -g -O1 -O2 -g -DNDEBUG` (effective -O2 — root cause confirmed),
  NEW shape `-fPIE -g -O1 -g -DNDEBUG` (effective -O1, `-g`/`-DNDEBUG`
  semantics preserved). Note the fixer's chosen override keeps `-DNDEBUG`,
  which is *more* faithful than the report's literal `-O1 -g` suggestion
  (that would have enabled assertions under TSan); disclosed as Deviation 4.

### W10-11/13/16 — ps1 fixes
- fetch_models.ps1:100-107 — `Get-CatalogEntry 'ggml-base.en.bin'` resolves to
  models.json whisper[0] (name matches), `$baseEn.url` is the commit-pinned
  `resolve/5359861c…/ggml-base.bin`; fallback to resolve/main only when no
  catalog entry. Same lookup the sha256 already uses; mirrors
  verify_model_hashes.sh full mode (catalog URL + catalog sha). Phi-4 GGUF
  untouched (no catalog entry exists). `if/else` assignment is valid WinPS 5.1.
- build_retry.ps1:58-66 — `LWF_BUILD_GRPC` removed (grep: absent from
  CMakeLists; only `LWF_BUILD_FULL` exists); `GRPC_URL=file://…grpc-v1.71.0-full.tar.gz`
  added, matching the documented override (CMakeLists:553-554, consumed
  :568-574) and the CI idiom (ci.yml:360, release.yml:91). Comment documents
  the fetch_deps.ps1 prerequisite.
- prepare_full_bundle.ps1:38-41 — `$($_)` removed; comment records why;
  cache-hit verification/staging paths untouched.

### W10-12 — gates + waiver
`Test-Tarball` (:41-44) runs `tar.exe -tzf` with no stderr redirect (the
WinPS 5.1 trap documented in fetch_deps.ps1; this script's EAP is 'Continue'
anyway); cache accept (:50-57) now requires length>0 AND a verified tarball
(self-healing discard + re-fetch); `.part` promotion (:68-78) verifies before
`Move-Item` and deletes the bad part otherwise. The manifest waiver is sound
and documented (script header :14-23 + FJ.md): the repo's own rule (per the
fetch_deps.ps1 manifest comment) is that pins must be computed from a real
download; no hash for any of the six tarballs exists anywhere in the repo
(re-grepped by tag/name — only two historical agent-ops docs mention the
names, with no hashes), and fabricating pins would violate the rule the
hardening exists to enforce. The structural gate closes the
truncation/corruption class; the mutable-tag exposure remains as a documented
follow-up (same class as the W10-3 burn-down, which covers the same vendor
set on the CMake side).

### W10-14/15 — release semantics
- Prerelease: `case "$TAG" in *-rc*|*-beta*|*-alpha*) → --prerelease` with
  default `--latest`, `release_flags` always populated (case has a default
  arm — `set -u` safe), array expanded `"${release_flags[@]}"`. Simulated:
  v0.2.0/v1.0.0 → --latest; -rc1/-beta2/-alpha.1 → --prerelease.
  `--prerelease`/`--latest` are gh's documented flags (the task text's
  `--prerelase=true` was a typo, correctly not copied).
- SOURCE_DATE_EPOCH: exported at release.yml:141-149 from
  `git log -1 --pretty=%ct` (works on the default depth-1 checkout), guarded
  against empty/non-positive, written to `$GITHUB_ENV` — so every later step
  in the job (configure, both build phases, cpack, sha256sum) inherits it.
  Consumers confirmed: CPack's DEB generator uses it for package timestamps
  (documented behavior since CMake 3.13 — cmake_minimum_required 3.16 here);
  gcc expands `__DATE__`/`__TIME__` from it. The step's comment honestly
  scopes the claim (metadata + macro timestamps stable; ELF bytes NOT claimed
  — no -ffile-prefix-map), so SHA256SUMS.txt is correctly described as still a
  per-run fingerprint.

### REGISTRATION — CMakeLists.txt
The 6f163de CMakeLists diff is exactly the 5-line FJ comment plus
`tests/test_fix_fg.cpp` and `tests/test_fix_ft.cpp` appended inside the
existing `add_executable(lwf_tests …)` argument list (unconditional block,
per the hand-off; the comment-inside-argument-list pattern is established by
the FA/FH precedents at :378-384). Both files exist, are tracked, and were
added by the parallel agents' commits (ac3875e, 3269d4d) — the registration
names match the created files exactly.

### NEW-NIT sweep
- YAML: all three workflows + dependabot.yml `yaml.safe_load` OK; structure
  dump confirms the concurrency groups/values and all timeouts.
- Action pinning: zero `uses:` lines in the diff; all three SHAs + version
  comments intact (checkout v7.0.1, cache v6.1.0, upload-artifact v4.6.2).
- No removed steps: named-step counts 27→28 (ci), 14→16 (release), 9→9
  (screenshot); every removed line in the diff is a one-line upgrade with its
  replacement present (apt lists, build lines + tee, TSan flags, cache keys,
  gh release create, seq windows, LWF_BUILD_GRPC, g3 FILES/count).
- g3-zig-check.sh: FILES has exactly 7 entries and the final message says
  "all 7"; header updated; the deleted WindowsClipboardInjector.cpp is gone
  from src/ (b9792a0) with only historical doc references remaining.
- `bash -n` on all 9 scripts PASS and on all 39 extracted bash `run:` blocks
  PASS (independently reproduced the fixer's 39-block count).
- The fixer's "display artifact" forensic note (evidence item 6) is accurate:
  a byte-level hex audit shows the cache-hit message bytes are literally
  `[have]` (hex `5b 68 61 76 65 5d`) in both the parent and current file —
  the `ave]` seen in tool output (including this reviewer's own first pass)
  is a display artifact, not file corruption.

## New nits (non-blocking, all informational)

1. **ci.yml concurrency does not dedupe the push+PR double-run.** Grouping by
   `github.ref` means a same-repo PR push fires `push` (refs/heads/<branch>)
   and `pull_request` (refs/pull/N/merge) into *different* groups, so both
   full runs still execute (they no longer accumulate per-ref, which is what
   the report's suggested fix targeted). Matches the reviewed spec verbatim;
   the `event_name`-keyed group idiom is the known follow-up if the
   double-run cost ever matters.
2. **The prerelease case pattern is case-sensitive.** `v1.0.0-RC1` (uppercase)
   would publish as `--latest` (simulated). Repo tag convention is lowercase
   (`v*-rc*` per the workflow comment), so this cannot fire today; a
   `shopt -s nocasematch` or an explicit `-[Rr][Cc]` pattern would close it.
3. **90-minute timeout on the windows legs is loose, not wrong** — those legs
   build only `lwf_tests` (the 31-42 min observed figure is the Linux full
   leg). Harmless: timeouts only bound hangs.

## Final verdict

**APPROVE.** All 14 in-scope findings are correctly fixed (two via verified
waived-as-done classifications, one — W10-12 — with a sound, honestly
documented partial fix + waiver), the registration is exactly the agreed
two-line hand-off, and the new-nit sweep found no defects introduced by the
commit. The three informational nits above are recorded for a future sweep;
none is a defect against the reviewed spec.
