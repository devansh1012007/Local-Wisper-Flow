# W07 STT providers — post-fix review (2026-12-21)

Scope: all 38 files under `src/stt/` (read fully), with cross-module tracing
into `src/core/SttRouter.*`, `src/core/ConsentGate.*`, `src/core/StreamingDictation.*`,
`src/core/DictationEngine.*`, `src/core/Redact.h`, `src/main.cpp` (both wirings),
`src/core/SettingsStore.cpp` and the STT tests. Waived items (D-2/D-3/D-4/D-9/D-10/D-12)
and everything DONE in docs/PROGRESS.md excluded. D-12 (WinHTTP session reuse) not re-reported.

## Findings summary

| ID | Sev | Cat | Location | One-line |
|---|---|---|---|---|
| W07-1 | P2 | bug | src/main.cpp:151-166, 807-822; src/core/DictationEngine.cpp:158-163 | `LocalWhisperProvider::RequestCancel` (R17-2 abort machinery) is unreachable in both production wirings — `LocalProviderStack` has no `RequestCancel` override, so the router's cancel is swallowed before it reaches local Whisper |
| W07-2 | P2 | edge | src/stt/cloud/GnaniProvider.cpp:84, ElevenLabsProvider.cpp:85, MuseProvider.cpp:97; docs/STT_CLOUD.md:102 | In-flight cloud POSTs are not cancellable — the three STT providers use the single-arg `Post`, never the R19-2 cancel-aware overload; cancel only lands between clips and a stuck request stalls the streaming worker (and daemon shutdown) up to the timeout, which for Muse is the effective-timeout floor (up to 600 s), not `stt_timeout_ms` as STT_CLOUD.md claims |
| W07-3 | P2 | doc | docs/STT_CLOUD.md:55-56 vs src/stt/cloud/ClipSplitter.cpp:5-18 | Doc claims clips are split "at silence boundaries (`ClipSplitter`)"; the code does fixed-frame cuts every 29.5 s, which cut words mid-syllable at the clip seam (reachable at default 30 s max recording) |
| W07-4 | P3 | edge | src/stt/cloud/ElevenLabsRequest.cpp:43-48,71; MuseRequest.cpp:28-33,59 | EL/Muse API keys go into request headers without the CR/LF validation Gnani got in R18-4 (GnaniRequest.cpp:59-62) — an env key containing CRLF injects an extra header line in WindowsHttpClient.cpp:196-205 |
| W07-5 | P3 | doc | src/core/SttRouter.cpp:33-54; docs/STT_CLOUD.md:120-124; provider `LogAttempt` (std::cerr) | Failed-attempt stats never reach any UI (the router discards `result.attempts`; no consumer outside tests/bench) and the `[stt]` attempt lines go to `std::cerr`, bypassing the `lwf::Log` file sink that `report` reads — on the Windows GUI build (the only platform with cloud STT wired) stderr is typically invisible |
| W07-6 | P3 | ux | src/core/SttRouter.cpp:33-49; src/core/ISttProvider.h:86-88 | In streaming mode the rolling context prompt is silently dropped on the cloud path (router uses `prompt` only for the local fallback) — unlike GrpcInferenceProvider.cpp:109-111, which surfaces the same drop with a debug log |

## Detail

### W07-1 — Local Whisper cancel plumbing is dead code in production (P2, bug)

**What.** `LocalWhisperProvider::RequestCancel` (LocalWhisperProvider.cpp:66-71) bumps
`cancel_generation_`, which `RunWhisper`'s `abort_callback` polls (R17-2). In both shipped
wirings this can never fire:

- Windows GUI: engine/streamer → `SttRouter::RequestCancel` (SttRouter.cpp:61-64) →
  `local_->RequestCancel()` where `local_` is `LocalProviderStack` (main.cpp:449-450).
- Linux daemon: same, with the second `LocalProviderStack` copy (main.cpp:994-995).

Both `LocalProviderStack` copies (main.cpp:151-166 and 807-822) override only
`Transcribe`/`ProcessText`; `RequestCancel` inherits the no-op default from
`IInferenceProvider.h:19`. The raw `LocalWhisperProvider` never sees the cancel.
Additionally, the engine's own one-shot cancel path (DictationEngine.cpp:158-163)
never calls `stt_.RequestCancel()` directly — forwarding happens only via
`streamer_->Cancel()` → `StreamingDictator.cpp:126-134` → router → (swallowed) stack.

**Why it matters.** A cancel (Escape) or app quit during a local transcription runs
`whisper_full` to completion anyway: wasted CPU, delayed cancel acknowledgement, and —
because `StreamingDictator::~StreamingDictator` (StreamingDictation.cpp:49-61) calls
`stt_.RequestCancel()` then `thread_.join()` — the engine/destructor can block on the
join for the full duration of the in-flight whisper call (a 120 s clip, the schema max
for `max_recording_ms`, can transcribe for tens of seconds on the base model). The unit
tests cannot catch this: the engine harness wires `FakeStt` directly into
`DictationEngine` (EngineHarness.h:52-55) and `FakeStt` has no `RequestCancel` override
(Fakes.h:151-177); no test covers the router→stack→provider chain for cancel.

**Suggested fix.** Add `void RequestCancel() override { stt_.RequestCancel(); }` to both
`LocalProviderStack` copies (main.cpp:151-166, 807-822). Optionally also forward from
`DictationEngine::RequestCancel` to `stt_` for the non-streaming one-shot path, and pin
the chain with a test that routes cancel through `SttRouter → LocalProviderStack →`
a recording fake.
**Confidence: high** — full call graph read end-to-end on both wirings; no test pins the
contrary.

### W07-2 — In-flight cloud STT requests are not cancellable; doc's bound is wrong for Muse (P2, edge)

**What.** `IHttpTransport` gained a cancel-token-aware `Post(request, cancel)` overload
(IHttpTransport.h:79-82), implemented by `WindowsHttpClient` via the `CancelWatcher`
close-from-another-thread mechanism (WindowsHttpClient.cpp:20-76, 133-135). Only
OpenRouterProvider uses it (`transport_.Post(request, &cancel_requested_)`,
OpenRouterProvider.cpp:370). All three STT providers call the single-argument
`Post` (GnaniProvider.cpp:84, ElevenLabsProvider.cpp:85, MuseProvider.cpp:97), so the
router's `cancel_requested_` flag (set by `SttRouter::RequestCancel`) is only observable
through the `cancel_check` poll between clips (e.g. GnaniProvider.cpp:67-72).

**Why it matters.** With a cloud provider enabled, a hung or slow endpoint blocks the
single streaming worker thread inside `WinHttpSendRequest` until the transport timeout
elapses: `StreamingDictator::Loop` is stuck, so the *next* dictation's segments queue
behind it (Busy/queue semantics, StreamingDictation.cpp:75-85, 174-216), and
`StreamingDictator::~StreamingDictator` joins that thread, so app/daemon shutdown can
hang for the same duration. The bound is `stt_timeout_ms` for Gnani/ElevenLabs
(clamped 1-60 s), but Muse computes an effective-timeout *floor* (R18-2,
MuseProvider.cpp:22-34: 10 s + 0.5 s per audio-second, capped at 600 s) — a full 595 s
Muse clip gets a 307.5 s timeout regardless of the setting. STT_CLOUD.md:102 states
"a stuck in-flight request is bounded by `stt_timeout_ms`", which is false for Muse.

**Suggested fix.** Give each provider an `std::atomic<bool> cancel_token` that its
cancel-check poll (or a small poller) sets, and pass `&cancel_token` to
`transport_.Post(request, &cancel_token)` at the three call sites; fix the
STT_CLOUD.md:102 sentence to name the Muse floor. (The transport side already exists
and is exercised by test_openrouter.cpp:476-496.)
**Confidence: high** — every call site of both `Post` overloads in the tree verified;
the between-clips-only behavior is pinned by the provider tests and documented, the
unbounded-for-Muse part contradicts the doc.

### W07-3 — "silence boundaries" doc claim vs fixed-frame clip cuts (P2, doc)

**What.** STT_CLOUD.md:55-56: "`GnaniProvider` … splits the audio into at most 29.5 s
clips **at silence boundaries** (`ClipSplitter`)". `SplitIntoClips`
(ClipSplitter.cpp:5-18) has no silence logic at all — it emits fixed
`max_clip_ms * sample_rate / 1000`-frame slices; gnani_provider_test.cpp:108-120 pins
exactly that (1040000 samples → 472000+472000+96000 frames).

**Why it matters.** Each clip is an independent cloud request and the transcripts are
joined with a single space (GnaniProvider.cpp:14-22), so a fixed boundary landing
mid-word produces a garbled word at each seam. It is reachable at default settings:
`max_recording_ms` default 30000 means a maxed-out dictation splits 29.5 s + 0.5 s
(the boundary lands mid-word with near-certainty over continuous speech), and the
schema allows 120000 ms (5 clips), or a continuous >29.5 s segment in streaming mode.

**Suggested fix.** Either implement silence-aware boundary snapping in `ClipSplitter`
(e.g. search a ±1 s window around the 29.5 s mark for an energy/VAD minimum, with the
fixed cut as fallback), or correct STT_CLOUD.md to state fixed 29.5 s cuts. The code
behavior is honest; the doc line is not.
**Confidence: high** — doc line, splitter code and the pinning test all read.

### W07-4 — EL/Muse API keys skip the CR/LF header validation (P3, edge)

**What.** R18-4 added `SafeSingleLine` rejection for values that land in headers
(GnaniRequest.cpp:42-49, applied to the api key id at :59-62, model at :66-68).
`BuildElevenLabsRequest` (ElevenLabsRequest.cpp:43-48) and `BuildMuseRequest`
(MuseRequest.cpp:28-33) validate only non-emptiness, then compose
`headers.emplace_back("xi-api-key", options.api_key)` (ElevenLabsRequest.cpp:71) /
`"Authorization: Bearer " + options.api_key` (MuseRequest.cpp:59).
`WindowsHttpClient::Execute` concatenates header values verbatim into the
CRLF-separated block (WindowsHttpClient.cpp:196-199), so an env value containing
CR/LF (possible on both Windows `SetEnvironmentVariable` and POSIX `execve`) injects an
extra header line. Every other value that reaches a multipart field or header from
config is guarded (Gnani language/model/key; keyterm bans; Muse JSON escaped by
nlohmann; EL `language_code` constrained to `[a-z]{2,3}` by LanguageMap).

**Why it matters.** Self-inflicted config only (the key comes from the user's own
environment), worst case a malformed request → vendor 400 → fallback to local. It is
an inconsistency in the R18-4 hardening class rather than an exploitable path.

**Suggested fix.** Apply the same `SafeSingleLine` check to `options.api_key` (reject,
like Gnani) in ElevenLabsRequest.cpp and MuseRequest.cpp; share the helper rather than
keeping three copies.
**Confidence: high** — all three request builders and the transport header composition
read; no test pins key validation for EL/Muse (or Gnani).

### W07-5 — Cloud attempt stats are invisible to the UI and to the log file (P3, doc)

**What.** STT_CLOUD.md:120-124 claims failed-attempt details are "stored in memory for
the UI and tests". `SttRouter::TranscribeWithPrompt` (SttRouter.cpp:33-54) keeps only
`result.text`/`result.success`/`result.cancelled` and discards `result.attempts`;
grep confirms no consumer of `.attempts` outside the providers, tests and the bench.
Separately, the providers' `LogAttempt` writes the `[stt]` line to `std::cerr`
(GnaniProvider.cpp:34-40, ElevenLabsProvider.cpp:34-40, MuseProvider.cpp:46-52),
bypassing the `lwf::Log` file sink (rotation, `RecentLines`, the log tail that
`report` redacts and writes). Nothing redirects stderr into that sink. On the Windows
GUI build — the only wiring where cloud STT is enabled — a GUI-subsystem process has no
visible stderr by default.

**Why it matters.** Content-wise the lines respect the README promise (provider,
request id, status, category, bytes, latency only — no key, no transcript), but the
promise's practical audience (the local log) never sees them, and the doc's UI claim
has no code behind it.

**Suggested fix.** Route `LogAttempt` through `lwf::Log::Info` (keeping the exact
field set), and either forward `attempts` to a UI-visible sink or fix
STT_CLOUD.md:120-124 to say "tests and the bench".
**Confidence: high** — sink mechanics, router return type and grep for consumers all
verified.

### W07-6 — Streaming rolling context is silently dropped for cloud providers (P3, ux)

**What.** In streaming mode each segment is transcribed with the rolling context
prompt (StreamingDictation.cpp:190,197 → `TranscribeWithPrompt`). The local path
forwards it (SttRouter.cpp:50-53 → `LocalWhisperProvider::MergePrompt`). The cloud path
cannot: `ISttProvider::Transcribe` has no prompt parameter (ISttProvider.h:86-88) and
`SttRouter` ignores `prompt` when the gate allows cloud (SttRouter.cpp:36-49). The
context is maintained and passed by the streamer on every segment and discarded every
time. `GrpcInferenceProvider` faces the identical limitation but surfaces it with a
debug log (GrpcInferenceProvider.cpp:105-111, R17-5 "surface the drop rather than
discarding it silently"); the router has no equivalent.

**Why it matters.** Mid-dictation continuity (names/entities established in earlier
segments) is preserved on local Whisper but lost on every cloud provider, degrading
seam quality on the opt-in path with no signal to the user or the log.

**Suggested fix.** Minimum: add a `lwf::Log::Debug("cloud stt dropped streaming
prompt")` in `SttRouter::TranscribeWithPrompt` when taking the cloud branch with a
non-empty prompt (parity with the gRPC provider). Full fix: extend
`ISttProvider::Transcribe` with a prompt/context parameter (Gnani has no documented
context field; Muse/Gnani could approximate it via `keyterms`, so the log-first option
is the honest one).
**Confidence: high** — interface, router, streamer and the gRPC precedent all read.

## Verified-clean areas

- **Privacy promises, code-verified**: keys only from env (main.cpp:396-398, 444-448
  via `ApiKeyEnvFor`; no api-key key in the settings schema; config.json never
  consulted for keys); no key material in any log or stored detail (LogAttempt field
  set; router warning logs only the category, SttRouter.cpp:47-48; details run through
  `RedactAuthValues`+`RedactSecret`, Redact.h:8-26,39-74; redaction pinned by
  gnani_provider_test.cpp:157-169 and the EL/Muse twins); audio-only-in-memory — WAV,
  multipart body and clip copies are `std::string`/vector allocations with no file I/O
  anywhere under `src/stt` (hygiene gate E4 also forbids it).
- **Failure taxonomy**: `ClassifyHttpStatus` (HttpStatus.cpp:3-23) maps 401/403→auth,
  429→rate_limited, 408→timeout, 413→payload, 5xx→server, other 4xx→invalid_request;
  transport exceptions split Timeout vs Network at the call sites; first failure
  aborts remaining clips and the router falls back to local (SttRouter.cpp:44-53);
  cancelled → empty transcript, no local re-run (SttRouter.cpp:39-43); empty
  transcript → success (per contract, test-pinned); malformed/missing-field/null/
  non-object/huge/unicode bodies handled by all three parsers via
  `parse(..., nullptr, false)` + `is_discarded`/`is_string` gates. Local-unavailable
  fallback degrades gracefully (exception caught per utterance,
  DictationEngine.cpp:546-553).
- **Mid-utterance upgrade impossible**: the routing decision (provider, consent) is a
  startup snapshot in `SttRoutingConfig`; a live env-key removal can disable cloud but
  nothing can enable or switch providers mid-session (providers are constructed once at
  startup, main.cpp:391-450); per `Transcribe` call the choice is made once before any
  audio is sent. No mid-utterance cloud/local switch exists in the call graph.
- **ClipSplitter math**: guards for empty/zero (ClipSplitter.cpp:8-10), `max(1,…)`
  floor at :11-12, short-remainder last clip at :13-16, and 64-bit `size_t` arithmetic
  throughout (595000 ms × 48000 Hz ≈ 2.86e10 fits; providers use 16 kHz — consistent
  with `kSampleRate=16000`, main.cpp:68/761, and `IAudioCapture` default).
- **WavEncoder**: correct 44-byte RIFF/fmt/data header, PCM(1)/mono(1)/16-bit, byte
  rate = rate×2, block align 2; valid header for empty audio; clamps to [-1,1] and
  maps non-finite samples to 0; −1.0 → 0x8001 / +1.0 → 0x7FFF; `data_bytes`/RIFF-size
  uint32 range is unreachable under the 120 s recording cap (≈3.84 MB) and Muse's 595 s
  clip (≈19 MB, also under the vendor's 32 MB body cap).
- **MultipartBuilder**: correct CRLF framing, terminating `--boundary--`, JSON part
  carries `Content-Type: application/json`, binary-safe `std::string` append for the
  audio bytes; fixed 18-char hex-suffixed per-vendor boundaries make an audio-byte
  collision negligible (~2^-144 per position); every config-derived value that can
  reach a part is CRLF-guarded or JSON-escaped (except the EL/Muse keys, W07-4).
- **LanguageMap**: `""`/`auto`/`indic-auto` → auto-detect; comma lists with
  whitespace-stripping and case folding; EL code restricted to `[a-z]{2,3}` (no
  injection surface); Muse bias uses only the fixed 25-language name table with
  dedupe; unknown tokens dropped; EL takes the first valid token, matching
  STT_CLOUD.md:155-158.
- **LocalWhisperProvider**: missing model path → constructor throws → caught at both
  mains (main.cpp:312-327, 961-974) → `UnavailableStt` → per-utterance catch →
  `EmitError`; the light-build E-01 honesty gate (P0-1) confirmed in place;
  `whisper_language` `""`/`auto` → `params.language = nullptr` (auto-detect);
  prompt merge truncates context word-wise under the 600-char cap; streaming seams
  (JoinTexts spacing/punctuation, 200-char rolling context) verified.
- **GrpcInferenceProvider**: deadline scales 10 s + 0.5 s/audio-s, capped 300 s
  (R17-4); `ActiveContextGuard` publishes/clears the context slot exception-safely;
  `RequestCancel` → `TryCancel` non-blocking; ProcessText 15 s deadline; channel
  released via member destruction (not constructed in shipped wiring — D-3 product
  decision, TUI hides `use_remote`).
- **WindowsHttpClient**: per-call handles/state (D-12 waived), error captured before
  close, 12002 → Timeout mapping (R18-1), status-query failure surfaced (R18-3),
  CancelWatcher close-then-join discipline correct (used by OpenRouter); lifetime
  ordering in main.cpp is safe (`http_client` declared before the providers/engine,
  destroyed after). Response headers parsed case-insensitively with leading-space
  trim.
- **Muse effective-timeout floor (R18-2)** correctly bounds below the 595 s clip cap
  and the 600 s/10-minute vendor limit; `stt_max_clips`/`stt_timeout_ms` schema clamps
  (1-200 / 1000-60000) prevent the zero/negative budget edges.
