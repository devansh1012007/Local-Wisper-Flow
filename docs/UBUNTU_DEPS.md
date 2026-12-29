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
| `libdbus-1-dev` | **Optional** (issue #84): the D-Bus session-bus connection behind the tray indicator. Probed at configure time with `find_path`/`find_library` - deliberately not pkg-config, because Debian's `dbus-1.pc` requires libsystemd - and compiled behind `LWF_HAVE_DBUS` | Tray indicator disabled: configure prints `libdbus-1 not found: tray indicator disabled` and the daemon otherwise builds and runs unchanged. At run time a missing session bus (`DBUS_SESSION_BUS_ADDRESS` unset and no `$XDG_RUNTIME_DIR/bus` socket) degrades the same way with a log line; the daemon never starts a session bus of its own |
| `libnotify-bin` | `notify-send` toasts (runtime, not build-time) | Toasts degrade to log lines |
| `wl-clipboard`, `xclip` | Clipboard handoff (runtime) | Injection fails with "install wl-clipboard or xclip" |

All X11/ncurses pieces are probed at configure time; a build on a minimal box
succeeds and the daemon reports the reduced capability set at startup
(`capabilities: x11_hotkey=… evdev_hotkey=… xtest_inject=… tui=… toasts=…`).

## Models and runtimes

- **ONNX Runtime** (not fetched by CMake, per AGENTS.md): the script drops the
  prebuilt release for the machine's architecture into
  `third_party/onnxruntime/` - `uname -m` selects the row of the table below,
  and the download and the sha256 verification both use the selected tarball
  (issue #89). Missing => configure still succeeds; VAD targets are skipped
  and the daemon runs without silence gating. P1-7: the download goes to a
  private mktemp dir (no predictable cross-run `/tmp` cache) and is verified
  against a pinned SHA-256 before extraction; a wrong hash aborts and deletes
  the partial download. The releases API has no v1.20.1 entry (no upstream
  checksum exists), so each artifact hash is the pin of record. Re-verify
  with `curl -fSL <release URL> | sha256sum`, or print the selection for
  this machine without downloading anything:
  `sh scripts/install_ubuntu_deps.sh --print-onnx-url` (and
  `--print-onnx-sha`).

  | `uname -m` | Release asset under `https://github.com/microsoft/onnxruntime/releases/download/v1.20.1/` | Size | SHA-256 | Pinned |
  |---|---|---|---|---|
  | `x86_64` | `onnxruntime-linux-x64-1.20.1.tgz` | 6,191,581 bytes | `67db4dc1561f1e3fd42e619575c82c601ef89849afc7ea85a003abbac1a1a105` | 2026-12-19 (QUESTIONS #10) |
  | `aarch64` | `onnxruntime-linux-aarch64-1.20.1.tgz` | 5,366,376 bytes | `ae4fedbdc8c18d688c01306b4b50c63de3445cdf2dbd720e01a2fa3810b8106a` | 2026-12-28, issue #89 (re-verified the same UTC day) |

  Both tarballs are release 1.20.1 (VERSION_NUMBER=1.20.1) at GIT_COMMIT_ID
  `5c1b7ccbff7e5141c1da7a9d963d660e5741c319`, with the same `include/` +
  `lib/` layout (`lib/libonnxruntime.so.1.20.1` = 16,559,416 bytes for x64,
  13,648,152 bytes for aarch64, upstream mtime 2024-11-19). Each hash was
  computed from the downloaded release asset in this project's build sandbox.
  Any other architecture stops the script before the apt step: no release is
  pinned for it. The other two layers are architecture-neutral - to build
  with the VAD on such a machine, install the packages below by hand and
  place an extracted ONNX Runtime for that architecture (`include/` +
  `lib/`) at `third_party/onnxruntime` yourself (or pass
  `-DONNXRUNTIME_DIR=<path>`, AGENTS.md).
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
on x86_64 and `local-wisper-flow_0.1.0_arm64.deb` on aarch64 (issue #89: the
Debian architecture and the file name both follow `CMAKE_SYSTEM_PROCESSOR`
through `cmake/DebianPackageArch.cmake` - x86_64/amd64 -> amd64,
aarch64/arm64 -> arm64; any other architecture fails the configure instead of
producing a mislabelled package). The binary's shared-library dependencies
are derived by `dpkg-shlibdeps` from the built binary on the packaging host,
so package on the architecture you ship (a native build on an arm64 host or
CI runner; cross-compiled packaging is not supported)
(binary + defaults + user systemd unit + desktop entry; D-1: the package
ships the speech engine). Layout: the binary and its default json files live
in `/usr/lib/local-wisper-flow/` (so `GetExeDir()` finds them),
`/usr/bin/local-wisper-flow` is an exec wrapper, the user unit goes to
`/usr/lib/systemd/user/localwisperflow.service` (activated per-user by
`local-wisper-flow autostart enable`). `packaging/debian/postinst` (issue
#78) is the one maintainer script: when a previously configured version is
configured again (upgrade or reinstall) it asks the already-running user
manager of every user whose runtime dir holds the daemon lock and the
sockets of a live session to try-restart the unit
(`systemctl --user --no-block --machine=<uid>@.host`), best-effort - it
never fails the install and runs nothing on a fresh install (FR-01, amended
by issue #78).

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

`LWF_BUILD_FULL=ON` pulls whisper.cpp + llama.cpp + miniaudio via
FetchContent (the gRPC fetch went with the removed inference client,
issue #42; see AGENTS.md for the offline tarball recipes and the
`patches/whisper-v1.9.3-ggml-alias.patch` vendor patch). Without it the daemon
still runs and exercises the hotkey/injector/notifier/TUI planes with a clear
"built with LWF_BUILD_FULL=OFF" notice.
