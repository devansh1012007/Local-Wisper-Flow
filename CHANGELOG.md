# Changelog

## Unreleased

- Added repository metadata, contribution guidance, dependency-update automation, and live CI status presentation.
- A `v*` tag now publishes the Ubuntu 24.04 `.deb` and its `SHA256SUMS.txt` through the release workflow; the workflow's Windows job is a portable-core MSVC validation leg while the Windows packaging (installer, ZIP, signing, `latest.json`) is parked with the GUI revival (KINK-10).

See [`docs/RELEASE.md`](docs/RELEASE.md) for the release history and process.
