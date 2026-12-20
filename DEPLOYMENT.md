# Distribution and update deployment

Local WisperFlow is a Windows desktop application, not a hosted web service. Its deployment path is the Windows installer or portable ZIP attached to a GitHub Release.

## Release channels

- **Online installer:** installs the app and retrieves model weights during first-run onboarding.
- **Full/offline installer:** contains the staged full model bundle.
- **Portable ZIP:** supports a manual portable installation.
- **Update manifest:** `latest.json` provides the in-app updater with the published version, URLs, and hashes.

## Operator checklist

1. Use the version-tagged GitHub Release rather than an arbitrary CI artifact.
2. Verify `SHA256SUMS.txt`.
3. For signed releases, verify the Authenticode certificate and timestamp. Unsigned releases are explicitly labelled and may trigger Windows SmartScreen.
4. Validate first-run model download/hash checks and confirm local speech recognition works without cloud credentials.
5. Enable cloud STT only after a user explicitly opts in.

No server deployment is required for the desktop app. The GitHub Release workflow is its distribution pipeline.


## Current Linux CI test blocker (2026-12-09)

The Linux build completes, but the test executable reports failures in the Insights page contract:

- The source-scan test expects the removed `ProgressPill` and `CategoryRowsFor` UI to be absent, while `InsightsPage.cpp` still references them.
- The shared layout-token test flags numeric spacing in `InsightsPage.cpp` (including the row spacing literal).

The earlier stale cursor variables in `test_dictionary_page.cpp` have been removed so the suite compiles. The remaining source/test mismatch is not resolved yet. Reconcile the intended two-card design with the implementation and token-based layout system, then require both Linux and Windows CI to pass before publishing a new release.
