# Local WisperFlow release process

The detailed release checklist is maintained in [`docs/RELEASE.md`](docs/RELEASE.md). It covers the single CMake version source, pre-tag validation, the Ubuntu `.deb` packaging and checksums, and the parked Windows packaging sequence (portable ZIP, installers, Authenticode signing, `latest.json` — dormant behind the GUI revival, KINK-10).

To publish a release:

```bash
git tag -a vX.Y.Z -m "Local WisperFlow vX.Y.Z"
git push origin vX.Y.Z
```

The existing `.github/workflows/release.yml` builds and tests the Ubuntu 24.04 package and creates a GitHub Release with the `.deb` and its `SHA256SUMS.txt`; it does not require a separate application server. Its Windows job only validates the portable core under MSVC (`lwf_tests`) — the Windows GUI and its installer/ZIP packaging do not build at HEAD and are parked until the KINK-10 revival.
