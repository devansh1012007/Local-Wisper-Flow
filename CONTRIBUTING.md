# Contributing to Local WisperFlow

Contributions are welcome across the C++ core, Windows desktop application, build system, speech pipeline, and documentation. The project prioritizes local-first behavior, predictable input handling, and explicit user control over networked services.

## Before making a change

For major UI, audio-pipeline, model-runtime, or provider changes, open an issue first. Keep pull requests focused and document any new dependency, runtime requirement, or permission.

## Local checks

For the Linux core build:

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j4
ctest --test-dir build --output-on-failure
```

For Windows packaging (currently parked with the Windows GUI revival, KINK-10), follow the build and package procedure in the README and run the portable-package audit.

## Privacy and behavior expectations

- Keep local Whisper recognition as the default path.
- Do not enable cloud speech recognition without an explicit consent flow.
- Do not write audio, transcripts, API keys, or personal dictionaries to logs or test artifacts.
- Preserve model-integrity checks and clear warnings for unverified model downloads.
- Keep transcript logging opt-in and clearly disclosed.
- Add tests for microphone failures, model failures, provider timeouts, cancellation, and paste behavior.

## Pull requests

Explain the user-visible behavior, affected platforms, test commands, dependencies, privacy impact, and known limitations. Include reproducible steps for UI or audio issues, but never attach real private recordings or transcripts.