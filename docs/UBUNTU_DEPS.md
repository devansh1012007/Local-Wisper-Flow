# Ubuntu dependencies (Linux port, plan 2026-11-21)

One-shot setup: `sh scripts/install_ubuntu_deps.sh` (no root needed; it
elevates only for `apt-get`). Everything below is what it installs and why.

## Build tools

| Package | Why |
|---|---|
| `build-essential`, `cmake` (>= 3.16), `ninja-build` | Toolchain; C++17 |
| `git` | FetchContent deps + the offline vendor-patch flow (AGENTS.md) |

## Platform libraries

| Package | Why | Missing at build time |
|---|---|---|
| `libx11-dev` | Global hotkey via `XGrabKey` (X11 sessions) | No X11 hotkey; daemon logs the reason |
| `libxtst-dev` (+ `libxi-dev`, pulled in) | Text injection via the XTest extension | Clipboard-only injection (copy + Ctrl+V) |
| `libncurses-dev` | The settings TUI (`./local-wisper-flow`, no flags) | Banner mode only |
| `libcurl4-openssl-dev` | The model downloader (`model install` / `setup`, P2-2/D-4): the ONLY Linux network surface, allowlisted in `scripts/check_no_network.sh` with justification | `model install` degrades to an honest refusal with the manual-copy instructions (FR-03) |
| `libnotify-bin` | `notify-send` toasts (runtime, not build-time) | Toasts degrade to log lines |
| `wl-clipboard`, `xclip` | Clipboard handoff (runtime) | Injection fails with "install wl-clipboard or xclip" |

All X11/ncurses pieces are probed at configure time; a build on a minimal box
succeeds and the daemon reports the reduced capability set at startup
(`capabilities: x11_hotkey=… evdev_hotkey=… xtest_inject=… tui=… toasts=…`).

## Models and runtimes

- **ONNX Runtime** (not fetched by CMake, per AGENTS.md): the script drops the
  prebuilt `linux-x64` release into `third_party/onnxruntime/`. Missing =>
  configure still succeeds; VAD targets are skipped and the daemon runs
  without silence gating. P1-7: the download goes to a private mktemp dir
  (no predictable cross-run `/tmp` cache) and is verified against a pinned
  SHA-256 before extraction; a wrong hash aborts and deletes the partial
  download. The pin itself is **pending owner action** (QUESTIONS #10):
  microsoft/onnxruntime publishes no checksum for v1.20.1 and the build
  sandbox cannot reach `github.com/microsoft/*` at all (network-level 404,
  verified 2026-12-01), so the script refuses the download until
  `ONNXRUNTIME_SHA256` in `scripts/install_ubuntu_deps.sh` is filled on a
  machine that can reach the URL (`curl -fSL <url> | sha256sum`).
- **silero_vad.onnx**: fetched into `<data dir>/models/` (`~/.local/share/
  LocalWisperFlow` unless `LWF_HOME` is set). Missing => same graceful
  degradation. P1-7/UP-N9: the fetch is now pinned to the silero-vad **tag
  v6.3** URL (byte-identical to the mutable master ref previously used; git
  blob `f3aa68d9`, verified 2026-12-01) and verified against
  `f6f4407b41e05e277e7f5cfd9b9ae957b1dfe763c6076a934734c0b448e09b31`
  (sha256 computed from the tag-pinned official repo URL on 2026-12-01,
  2,204,103 bytes) before it is moved into place.
- **whisper model** (e.g. `ggml-base.en.bin`): `local-wisper-flow model
  install ggml-base.en.bin` (or `setup` step 3) downloads the pinned URL from
  `models.json` with a consent prompt that names the host, streams it into
  `<data dir>/models/` and verifies the sha256 before accepting the file
  (FR-03; an unpinned catalog entry is refused, not warned about). Manual
  placement (next to the binary or in `<data dir>/`, `whisper_model_path`
  points at it) still works. Evidence that this is the only network path:
  `docs/agent-ops/20261219-ubuntu-prod-le/fr03-strace.txt` - zero network
  syscalls for doctor/status/report/smoke; DNS+443 to the pinned host only
  during the consented install, and the downloaded file's sha256 matched the
  catalog pin.

## Packaging (P2-8)

`cpack -G DEB` from a FULL build tree produces `local-wisper-flow_0.1.0_amd64.deb`
(binary + defaults + user systemd unit + desktop entry; D-1: the package
ships the speech engine). Layout: the binary and its default json files live
in `/usr/lib/local-wisper-flow/` (so `GetExeDir()` finds them),
`/usr/bin/local-wisper-flow` is an exec wrapper, the user unit goes to
`/usr/lib/systemd/user/localwisperflow.service` (activated per-user by
`local-wisper-flow autostart enable` - no root actions beyond placing
files, FR-01).

## Session behavior (decision D3/D4)

| Session | Hotkey | Injection |
|---|---|---|
| X11 | `XGrabKey` chords, unprivileged | XTest direct typing; clipboard+Ctrl+V fallback |
| Wayland | evdev opt-in (`hotkey_evdev_enabled=true` + `input` group: `sudo usermod -aG input $USER`, then re-login) or the `--trigger toggle` desktop-shortcut fallback (P2-7; socket in `$XDG_RUNTIME_DIR`, mode 0600) | clipboard copy + "press Ctrl+V" toast |
| Headless | none (documented limit) | disabled (fails with a clear error) |

The evdev backend is **opt-in and keylogger-adjacent by construction**: any
reader of `/dev/input` sees all keys. It ships disabled.

## Full build

```sh
cmake -S . -B build-full -DCMAKE_BUILD_TYPE=Release -DLWF_BUILD_FULL=ON
cmake --build build-full -j$(nproc)
# phase 1 is EXPECTED to end with the llama ggml-closure link failure
# (the same two-phase shape as the Windows release pipeline) - re-configure:
cmake -S . -B build-full -DCMAKE_BUILD_TYPE=Release -DLWF_BUILD_FULL=ON
cmake --build build-full -j$(nproc)
ctest --test-dir build-full
```

`LWF_BUILD_FULL=ON` pulls whisper.cpp + llama.cpp + miniaudio + gRPC via
FetchContent (see AGENTS.md for the offline tarball recipes and the
`patches/whisper-v1.9.3-ggml-alias.patch` vendor patch). Without it the daemon
still runs and exercises the hotkey/injector/notifier/TUI planes with a clear
"built with LWF_BUILD_FULL=OFF" notice.
