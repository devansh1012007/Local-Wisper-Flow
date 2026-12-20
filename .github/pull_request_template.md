## User problem
Describe the dictation, audio, desktop UI, model, or packaging issue.

## Implementation
- 

## Audio, privacy, and platform review
- [ ] Local Whisper remains the default STT path.
- [ ] Cloud STT requires explicit user consent.
- [ ] Audio, transcripts, dictionaries, and API keys are not leaked to logs.
- [ ] Cancellation, timeout, and provider-fallback behavior are covered.
- [ ] Windows/Linux behavior is stated accurately.

## Verification
- [ ] CMake configure/build
- [ ] `ctest --test-dir build --output-on-failure`
- [ ] Windows package/import-table audit when packaging changes

## User-visible impact
Screenshots, supported OS versions, dependencies, and known limitations:
