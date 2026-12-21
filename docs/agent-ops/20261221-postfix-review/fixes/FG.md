# FG fix record — STT providers (wave B, 2026-12-21)

> Orchestrator note: the FG fixer agent completed all code + tests but hit
> its context deadline before writing this report; this record is the
> orchestrator's summary from the landed diff. Deep verification is the
> reviewer wave's job (RV-FG).

Scope: `src/stt/cloud/*` providers + requests, `src/core/SttRouter.*`,
`src/core/StreamingDictation.*`, new `tests/test_fix_fg.cpp` (registered by
FJ in CMakeLists).

| Finding | Fix (from the diff) |
|---|---|
| W07-2 (P2) in-flight cloud POSTs not cancellable | `IHttpTransport.h` gained a poll-function Post bridge (cancel token seam, R19-2 shape); all three providers (Gnani/ElevenLabs/Muse) adopt it so `RequestCancel` aborts the blocking POST |
| W07-4 (P3) CRLF injection in EL/Muse keys | `ElevenLabsRequest.cpp` / `MuseRequest.cpp` gained the R18-4 CR/LF rejection Gnani already had |
| W07-5 (P3) invisible attempt stats | provider attempt lines + the router's per-decision summary now go to the `lwf::Log` file sink (what report/doctor read), not std::cerr; per-Transcribe aggregation, no per-clip spam |
| W07-6 (P3) silently dropped rolling prompt | a non-empty prompt dropped on a cloud attempt logs at Debug (GrpcInferenceProvider parity) |
| W03-5 (P2) per-utterance cloud latch | SttRouter gained an `allow_cloud`-style seam; StreamingDictation latches cloud-off for the REST of the utterance after a failed cloud attempt (README's fallback promise), resets on the next utterance; local serves every segment meanwhile |

Tests: `tests/test_fix_fg.cpp` pins all five behaviors (IHttpTransport fake
seam + log-file seam). Suite evidence: 603 cases / 13,558 assertions green
after integration (Release, orchestrator run).
