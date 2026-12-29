# Distribution and update deployment

Local WisperFlow is a desktop application, not a hosted web service. The published artifact today is the Ubuntu 24.04 `.deb` attached to a GitHub Release; the Windows installer/portable-ZIP packaging is parked with the Windows GUI revival (KINK-10) and does not ship at HEAD.

## Release channels

Shipping today:

- **Ubuntu `.deb`:** `local-wisper-flow_<version>_amd64.deb`, built by the `ubuntu-release` job of the release workflow (`cpack -G DEB`), published with a `SHA256SUMS.txt` covering the `.deb`. The arm64 package `local-wisper-flow_<version>_arm64.deb` comes from the `ubuntu-release-arm64` job on an arm64 runner and is attached to the same release with its own `SHA256SUMS-arm64.txt` (issue #89).

Parked with the Windows GUI (KINK-10) — returns with the GUI revival:

- **Online installer:** installs the app and retrieves model weights during first-run onboarding.
- **Full/offline installer:** contains the staged full model bundle.
- **Portable ZIP:** supports a manual portable installation.
- **Update manifest:** `latest.json` provides the in-app updater with the published version, URLs, and hashes.

## Operator checklist

1. Use the version-tagged GitHub Release rather than an arbitrary CI artifact.
2. Verify `SHA256SUMS.txt` (it covers the published `.deb`).
3. Tag only from a green branch CI run (the Ubuntu core/port and ThreadSanitizer legs plus the Windows MSVC portable-core leg must all pass).
4. Validate first-run model download/hash checks and confirm local speech recognition works without cloud credentials.
5. Enable cloud STT only after a user explicitly opts in.
6. When the Windows installer channel returns (KINK-10), verify the Authenticode certificate and timestamp for signed releases; unsigned releases are explicitly labelled and may trigger Windows SmartScreen.

No server deployment is required for the desktop app. The GitHub Release workflow is its distribution pipeline.

Historical note (resolved): the 2026-12-09 "Current Linux CI test blocker" entry that used to live here (Insights page source-scan mismatches) is resolved — the cited tests were removed from the tree and the suite is green.
