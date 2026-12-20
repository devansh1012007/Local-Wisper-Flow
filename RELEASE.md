# Local WisperFlow release process

The detailed release checklist is maintained in [`docs/RELEASE.md`](docs/RELEASE.md). It covers the single CMake version source, pre-tag validation, Windows build, portable ZIP, online/full installers, optional Authenticode signing, checksums, and `latest.json`.

To publish a release:

```bash
git tag -a vX.Y.Z -m "Local WisperFlow vX.Y.Z"
git push origin vX.Y.Z
```

The existing `.github/workflows/release.yml` builds and tests the Windows application, packages release assets, and creates a GitHub Release. It does not require a separate application server: distribution is through signed/unsigned Windows installer and portable package assets.
