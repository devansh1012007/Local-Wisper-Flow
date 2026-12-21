# Release process

From tag to published release. The release workflow
(`.github/workflows/release.yml`) runs two jobs on every `v*` tag — the
Ubuntu `.deb` production job and the Windows MSVC core-validation job —
while the Windows packaging is parked with the GUI revival (KINK-10);
this document is the checklist and the manual fallback.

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
- The `.deb` package name (`local-wisper-flow_<version>_amd64.deb`) and its
  CPack version follow it too; the release job warns if the tag disagrees.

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

Two jobs run on every `v*` tag.

**`ubuntu-release` (ubuntu-24.04) — the production `.deb`:**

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

**`windows-release` (windows-2022) — MSVC core validation:**

1. Restore the dependency caches (`fetch_deps.ps1` tarballs).
2. Configure VS 2022 with the vendored tarball overrides.
3. Build `lwf_tests` (the portable core only) and run `ctest -R lwf-tests`.

**Parked with the Windows GUI (KINK-10).** The Windows GUI frontend does not
compile at HEAD (the `LWF_GUI` option is off), so no `LocalWisperFlow.exe`,
installer or portable ZIP is produced, and `latest.json` is not emitted while
there is no Windows app to update. The proven step sequence —
`scripts/package_windows.ps1` -> `dist/LocalWisperFlow-x.y.z-win64.zip` (with
the import-table audit), `iscc /DAppVersion=x.y.z installer/lwf.iss` -> the
online installer (full/offline variant via `/DFullBundle`), the conditional
Authenticode signing, the Windows `SHA256SUMS.txt`/`latest.json` emission and
the draft-release step — lives in the workflow's history (pre-2026-12-21)
and in `scripts/package_windows.ps1` + `installer/lwf.iss`, kept ready for
the GUI revival.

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

- Verify the `.deb` and `SHA256SUMS.txt` are attached to the release and the
  checksum verifies.
- The in-app update check and `latest.json` are dormant with the Windows
  packaging (KINK-10). When that channel returns: verify `latest.json` on
  the release is fetchable and its URLs resolve, and confirm Settings >
  General > "Check for updates" reports the new version on the previous
  release's build.
- Update NOTICE.md if the dependency set changed; run `check_licenses.sh`.
