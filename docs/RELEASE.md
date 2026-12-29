# Release process

From tag to published release. The release workflow
(`.github/workflows/release.yml`) runs three jobs on every `v*` tag — the
Ubuntu `.deb` production job for amd64 (it owns the release creation), its
arm64 twin (`ubuntu-release-arm64`, which attaches the aarch64 `.deb` to the
same release), and the Windows job (MSVC GUI app build + the Windows
packaging, revived 2026-12-28 with the KINK-10 revival); this document is
the checklist and the manual fallback.

## 1. Version bump (single source)

`CMakeLists.txt` `project(LocalWisperFlow VERSION x.y.z)` is the single
version source:

- `src/core/AppVersion.h` gets it via the `LWF_APP_VERSION` compile
  definition (About page, crash reports, update check).
- `build/LocalWisperFlow.rc` (VERSIONINFO) is configured from it at build time.
- `build/app.manifest` (Windows assembly manifest) is templated from
  `source/app.manifest.in` via `configure_file(... @ONLY)`; the assembly
  version comes from project(VERSION).
- The Inno Setup installer accepts it via `iscc /DAppVersion=x.y.z`.
- `scripts/package_windows.ps1` extracts it from CMakeLists.txt for the zip
  name.
- The `.deb` package names (`local-wisper-flow_<version>_amd64.deb` on
  x86_64, `local-wisper-flow_<version>_arm64.deb` on aarch64 - the Debian
  architecture follows the build target through `cmake/DebianPackageArch.cmake`)
  and the CPack version follow it too; the release jobs warn if the tag
  disagrees.

Bump the project version in the release commit, then tag.

## 2. Pre-tag gates

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build -j4
ctest --test-dir build --output-on-failure
sh scripts/check_hygiene.sh
sh scripts/check_no_network.sh
sh scripts/check_licenses.sh
sh scripts/verify_model_hashes.sh --lint   # catalog sanity, no network
sh scripts/verify_model_hashes.sh          # downloads every model, sha256-checks
```

The full `verify_model_hashes.sh` run downloads ~3.3 GB once (kept in
`$TMPDIR/lwf-model-verify`, re-run only retries failures). Do not ship a
release whose catalog entries have not passed it: the in-app downloader
refuses a hash mismatch, and a release pointing at unverified bytes breaks
every new install. URLs must stay pinned to 40-hex commit revisions - the
lint step fails on any moving `resolve/main` URL.

## 3. Tag and push

```sh
git tag -a vX.Y.Z -m "Local WisperFlow vX.Y.Z"
git push origin vX.Y.Z
```

## 4-9. What release.yml does

Three jobs run on every `v*` tag.

**`ubuntu-release` (ubuntu-24.04) — the production `.deb` (amd64):**

1. Install platform dependencies; configure the FULL tree
   (`LWF_BUILD_FULL=ON`).
2. Two-phase build (phase 1 is the llama_ext bootstrap whose app link fails
   on the expected ggml-closure; phase 2 re-configures and builds).
3. `ctest` on the same build.
4. `cpack -G DEB` -> `local-wisper-flow_<version>_amd64.deb` (the job fails
   unless exactly one `.deb` is produced, and warns if the package version
   disagrees with the tag).
5. `SHA256SUMS.txt` over the `.deb` only.
6. `gh release create` with the `.deb` + `SHA256SUMS.txt` (published, not a
   draft).

**`ubuntu-release-arm64` (ubuntu-24.04-arm) — the arm64 `.deb` (issue #89):**

A step-for-step mirror of `ubuntu-release` on GitHub's arm64 runner: the
same two-phase full build, G1 and `ctest`, `cpack -G DEB` ->
`local-wisper-flow_<version>_arm64.deb` (the job also fails unless the
package is stamped `Architecture: arm64`), `SHA256SUMS-arm64.txt` over that
`.deb`. It does NOT create the release: it waits for `ubuntu-release` to
have created it (up to 60 minutes) and then attaches the `.deb` +
`SHA256SUMS-arm64.txt` with `--clobber` - the same owner/attacher split as
the Windows job below. The dependency cache key carries the runner
architecture, so the amd64 and arm64 builds never share build products.

**`windows-release` (windows-2022) — MSVC GUI app + Windows packaging
(revived 2026-12-28 with the KINK-10 compile revival + page wiring):**

1. Restore the dependency caches (`fetch_deps.ps1` tarballs, the llama
   bootstrap dirs).
2. Configure VS 2022 twice with the vendored tarball overrides and
   `-DLWF_GUI=ON` (the two-phase `llama_ext` bootstrap, the same recipe as
   ci.yml's windows-gui leg).
3. Build `local-wisper-flow` + `lwf_tests` and run `ctest -R lwf-tests` on
   the same build.
4. `scripts/package_windows.ps1` -> `dist/LocalWisperFlow-x.y.z-win64.zip`
   (import-table audit included), `scripts/prepare_full_bundle.ps1` ->
   hash-verified model weights for the offline installer.
5. `iscc /DAppVersion=x.y.z installer/lwf.iss` (+ `/DFullBundle`) -> the
   online and full installers.
6. Conditional Authenticode signing (only when the signing secrets exist;
   otherwise the artifacts ship unsigned - see below).
7. `SHA256SUMS-windows.txt` + `latest.json` (the in-app update check's
   redirect-stable file; `notes_url` points at the release page).
8. Attach everything to the tag's release. **Two-job split:** ubuntu-release
   owns the release creation (it publishes the production `.deb` +
   `SHA256SUMS.txt`); this job waits for the release to exist and then
   attaches the Windows artifacts - the two platform jobs never race the
   release object, and the per-platform manifest files keep distinct names.

## Code signing without paying (current path)

- **SignPath Foundation** provides free code signing for open-source
  projects (public repo, application + review required). When approved, wire
  their GitHub Action in place of the raw `signtool` step and record the
  certificate subject in SECURITY.md.
- Interim: unsigned releases + SHA256SUMS (the workflow does this today).
- Self-signed certificates are free but do NOT remove the SmartScreen
  warning (Windows only trusts them on machines that installed the cert) -
  useful only to test the signing step itself.
- Paid options (Azure Trusted Signing ~$10/mo, OV/EV certificates) are
  documented here for completeness but are not used while the project is
  zero-budget.

## After publishing

- Verify both `.deb` files (`local-wisper-flow_<version>_amd64.deb` and
  `local-wisper-flow_<version>_arm64.deb`) are attached to the release, that
  `SHA256SUMS.txt` covers the amd64 package and `SHA256SUMS-arm64.txt` the
  arm64 one, and that each checksum verifies against its file.
- The in-app update check reads `latest.json` (re-emitted since the 2026-12-28
  Windows packaging revival): verify it on the release is fetchable, its URLs
  resolve, and confirm Settings >
  General > "Check for updates" reports the new version on the previous
  release's build.
- Update NOTICE.md if the dependency set changed; run `check_licenses.sh`.
