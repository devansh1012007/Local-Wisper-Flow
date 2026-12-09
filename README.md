# EchoFlow — Local-First Voice Dictation

[![License: MIT](https://img.shields.io/badge/License-MIT-yellow.svg)](LICENSE)

[![CI](https://github.com/devansh1012007/Local-Wisper-Flow/actions/workflows/ci.yml/badge.svg)](https://github.com/devansh1012007/Local-Wisper-Flow/actions/workflows/ci.yml)
[![Release workflow](https://github.com/devansh1012007/Local-Wisper-Flow/actions/workflows/.github/workflows/release.yml/badge.svg)](https://github.com/devansh1012007/Local-Wisper-Flow/actions/workflows/.github/workflows/release.yml)

EchoFlow is a Windows desktop dictation application: hold a hotkey, speak, and the recognized text is inserted into the active application. Speech recognition and optional text cleanup can run locally, with cloud speech-to-text available only through an explicit opt-in flow.

The repository keeps its historical name, `Local-Wisper-Flow`; the user-facing application is branded **EchoFlow**.

## Product overview

- **Press-to-talk capture:** hotkey-driven recording with voice activity detection and a compact overlay.
- **Local speech recognition:** Whisper.cpp processes audio on-device by default.
- **Optional local cleanup:** a local LLM can clean up dictated text without sending it to a hosted model.
- **Dictation workflow:** spoken commands, personal dictionary, snippets, app-specific paste behavior, and transcript history.
- **Streaming transcription:** long dictations can be committed in segments at pauses.
- **Privacy controls:** no telemetry; cloud speech recognition remains disabled until the user explicitly opts in.
- **Fallback behavior:** model or provider failures can fall back to local recognition rather than silently switching a local session to cloud processing.

## Processing flow

```mermaid
flowchart LR
    MIC["Microphone"] --> VAD["Voice activity detection"]
    VAD --> STT["Local Whisper STT"]
    STT --> CMD["Commands, dictionary and snippets"]
    CMD --> CLEAN["Optional local LLM cleanup"]
    CLEAN --> PASTE["Paste into active application"]
    STT -. explicit opt-in .-> CLOUD["Cloud STT provider"]
    CLOUD --> PASTE
```

## Technology

| Area | Technology |
|---|---|
| Desktop application | C++17, Dear ImGui |
| Build | CMake |
| Speech-to-text | whisper.cpp |
| Voice activity detection | Silero VAD (ONNX Runtime) |
| Optional text cleanup | Local GGUF LLM runtime |
| Streaming / service integration | gRPC |
| Tests | CTest and project-specific core test suites |

## Build and test

### Linux core build

This builds the engine, pipeline, tests, and benchmarks without the Windows GUI:

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j4
ctest --test-dir build --output-on-failure
```

### Windows desktop build

Use a C++17 toolchain and CMake. The full build can fetch or build external dependencies, including llama.cpp, whisper.cpp, miniaudio, gRPC, GLFW, and Dear ImGui.

The development workflow uses a two-phase configure so the locally built llama/ggml package can be discovered on the second configure. When a local, complete gRPC source archive is required, point `GRPC_URL` at its location:

```powershell
cmake -S . -B build -G "MinGW Makefiles" -DCMAKE_BUILD_TYPE=Release -DGRPC_URL=file:///C:/path/to/grpc-full.tar.gz
cmake --build build -j4

# Reconfigure after the external llama/ggml project has installed its package.
cmake -S . -B build -G "MinGW Makefiles" -DCMAKE_BUILD_TYPE=Release -DGRPC_URL=file:///C:/path/to/grpc-full.tar.gz
cmake --build build -j4
```

Replace the example archive path with the path on your machine. Do not reuse a build directory configured with a different CMake generator; create a clean build directory when switching toolchains.

To produce the portable Windows package:

```powershell
powershell -ExecutionPolicy Bypass -File scripts/package_windows.ps1
```

The packaging script creates a versioned ZIP and audits the executable's import table for unexpected runtime DLL dependencies.

## Models and first run

The onboarding flow helps configure the Whisper model and optional cleanup model. Model weights are not bundled with the installer; they are downloaded separately and checked against a SHA-256 digest when a known digest is available.

| Model | Purpose |
|---|---|
| Whisper `ggml` model | Speech recognition |
| Qwen2.5 Instruct GGUF | Optional local text cleanup |
| `silero_vad.onnx` | Voice activity detection |

## Privacy and data handling

- Dictation is local by default.
- Cloud STT requires explicit consent and provider credentials.
- Audio is held in memory for cloud requests; provider calls are not made unless a cloud provider is enabled.
- Transcript history is stored locally when enabled.
- `debug_log_transcripts` can write recognized text to logs; keep it disabled when transcript content is sensitive.

See [`PRIVACY.md`](PRIVACY.md), [`SECURITY.md`](SECURITY.md), and [`docs/STT_CLOUD.md`](docs/STT_CLOUD.md) before enabling remote providers.

## Documentation

The `docs/` directory contains architecture notes, speech-provider details, build notes, and operational guidance. See [`NOTICE.md`](NOTICE.md) for third-party component and model notices.

## Project governance

- [Contributing guidelines](CONTRIBUTING.md)
- [Security policy and private vulnerability reporting](SECURITY.md)

## License

This project is licensed under the **MIT License**. You may use, modify, distribute, and sublicense the project in accordance with the terms in [`LICENSE`](LICENSE).

Third-party dependencies, model weights, datasets, and other bundled assets may be governed by separate licenses. See their respective notices and terms.

## Repository metadata, releases, and deployment

- [GitHub About description and topic tags](.github/REPOSITORY_METADATA.md)
- [Release process](RELEASE.md) · [Changelog](CHANGELOG.md)
- [Deployment guide](DEPLOYMENT.md)
- [CI workflow](.github/workflows/)
- [Dependency update automation](.github/dependabot.yml)
