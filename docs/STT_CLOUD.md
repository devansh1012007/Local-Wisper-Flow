# Cloud STT providers (Gnani Prisma, ElevenLabs Scribe, Meta Muse Voice)

Local WisperFlow keeps Whisper fully on-device by default. This feature adds
an **opt-in** cloud path through three providers - Gnani Prisma
(`api.vachana.ai`, STT v3), ElevenLabs Scribe (`api.elevenlabs.io`), and Meta
Muse Voice Transcribe (`api.meta.ai`) - with a strict consent gate and a
one-way fallback to local transcription.

## Opt-in model

Cloud STT is used only when **all three** hold:

1. `stt_provider` names a cloud provider in `config.json`
   (`gnani`, `elevenlabs`, or `muse`; default `local`),
2. `stt_consent_accepted` is `true` (default `false`),
3. the provider's key environment variable is set
   (`GNANI_API_KEY` / `ELEVENLABS_API_KEY` / `META_MODEL_API_KEY`).

Anything else routes to the existing local chain (Whisper; `use_remote` is
reserved — the gRPC client was removed with issue #42). When cloud is selected
but fails — auth, rate limit, timeout, network, 5xx, malformed response — the
router retries nothing and **falls back to local for that utterance**. The clip
budget running out is one more failure category (`clip_budget_exceeded`): when
the audio needs more clips than `stt_max_clips` allows, the provider refuses
to return the partial transcript and fails instead — a client-side budget of
ours, not a vendor contract — so the router re-transcribes the full audio on
local Whisper rather than silently truncating the text. The reverse never
happens: local is never upgraded to cloud mid-utterance. Two results never
fall back:

- an empty cloud transcript (per the Gnani contract, empty is a success), and
- a cancelled cloud transcription (the user asked to stop).

The decision logic lives once, in `EvaluateCloudConsent`
(`src/core/ConsentGate.*`); the router, the main wiring, and the Settings >
Cloud tab all consume the same verdict.

## Configuration

| Key | Default | Meaning |
| --- | --- | --- |
| `stt_provider` | `local` | `local`, `gnani`, `elevenlabs`, or `muse` (unknown values warn + stay local) |
| `stt_consent_accepted` | `false` | Consent gate; cloud is refused without it |
| `stt_cloud_dictionary_off` | `false` | Issue #40 opt-out: stop attaching personal-dictionary terms to cloud requests (audio still goes; applies after restart because the provider pins its term list at construction) |
| `stt_language` | `indic-auto` | Provider-neutral language hint: ISO code or comma list (e.g. `kn,hi`); mapped per provider by `LanguageMap` |
| `stt_timeout_ms` | `15000` | Per-request timeout for one clip request (clamped to 1000-60000). Issue #38 additionally derives the whole-utterance deadline from it: `stt_timeout_ms * (stt_max_clips + 1)`, enforced by the retry transport below (the `+1` is one request's worth of slack for the single retry) |
| `stt_max_clips` | `40` | Request budget per dictation (clamped 1-200; ~30 s Gnani/ElevenLabs clips, ~10 min Muse clips). Audio needing more clips than the budget fails with `clip_budget_exceeded` (counts-only warning, then local fallback) instead of returning truncated text |

All keys are additive and type-tolerant like every other optional key: wrong
types produce a warning and keep the default; out-of-range values are clamped.

The API key is read **only** from the provider's environment variable
(`GNANI_API_KEY` / `ELEVENLABS_API_KEY` / `META_MODEL_API_KEY`) and is never
written to any file, log, or error message. Do not put it in `config.json`.

## Data flow

1. The engine hands the trimmed speech interval (16 kHz mono float PCM) to
   `SttRouter` (`src/core/SttRouter.*`) through the unchanged
   `IInferenceProvider` seam.
2. `SttRouter` checks the consent gate, picks cloud or local, and owns the
   cloud-to-local fallback.
3. `GnaniProvider` (`src/stt/cloud/GnaniProvider.*`) splits the audio into
   at-most-29.5 s clips (`ClipSplitter`, issue #37: when the audio overflows
   a clip it cuts at the quietest 100 ms span in the last 2.5 s before the
   cap point - judged with the shared `kVadAmplitudeFloor` convention - so
   the boundary lands in a pause instead of mid-word; when nothing near the
   limit is quiet it falls back to the exact cap point, the old fixed-stride
   behavior; the per-clip transcripts are joined with a single space),
   encodes each clip to an in-memory WAV (`WavEncoder`, 16-bit PCM mono), and
   builds the multipart body from `GnaniContract.h` (`MultipartBuilder`,
   `GnaniRequest`).
4. `WindowsHttpClient` (`src/stt/cloud/WindowsHttpClient.*`, one of the two
   WinHTTP transports allowed by the privacy gate - the other is
   `src/os/WindowsDownloader.*`) performs the HTTPS POST and returns
   status/headers/body.
   Since issue #38 the client holds one WinHTTP session
   for its lifetime, so clips after the first reuse the pooled TLS connection
   instead of re-opening a session per request, and the providers actually see
   a `RetryingTransport` (`src/stt/cloud/RetryingTransport.*`) wrapped around
   it - see the retry section below.

5. `GnaniResponse` parses success and the three documented error body shapes
   and classifies them into `SttErrorCategory`; the provider aborts remaining
   clips on the first failure and records per-request statistics.

Personal dictionary words ride along as `keyterms` (capped at 200, filtered for
commas/line breaks), mirroring the local initial-prompt hint. Muse receives the
same words as a `keywords` array. `stt_cloud_dictionary_off` (issue #40) empties
the payload for every provider - audio-only requests, local dictionary behavior
untouched; the consent copy in the GUI and README names the terms instead of
claiming recordings-only.

## Privacy rules

- **Audio never touches disk.** WAV bytes are built in memory per request and
  freed with the request.
- **Logs carry only**: provider name, request id, HTTP status, error category,
  byte counts, latency in ms. Never the API key, the audio, or the transcript.
- **Network allowlist** (`scripts/check_no_network.sh`): direct network APIs
  may only live in `src/os/WindowsDownloader.*`, `src/os/LinuxDownloader.*`
  and `src/stt/cloud/WindowsHttpClient.*` — the gRPC inference client that
  was the fourth allowlisted file was removed with issue #42; cloud
  endpoint names may only appear in `src/stt/cloud/` (the endpoint confinement
  is mirrored by `scripts/check_hygiene.sh`, which also guards the OS-header
  rules).

## Verify the contract before trusting the cloud path

The sandbox that produced this code cannot reach `api.vachana.ai`, so the
request/response shapes above follow the written contract plus defensive
parsing; **nothing here has been integration-tested against the live API.**
The offline smoke script the original S0 plan called for was lost with the
dev-environment reset and is not rebuilt, so the live check is the first real
dictation:

1. On the Windows build (cloud STT is wired only there today - the Linux
   daemon routes every dictation through the local chain), set the provider's
   key in the environment, accept the consent notice, and dictate a
   sentence.
2. Check the `[stt]` log lines (provider, request id, HTTP status, error
   category, byte counts, latency) - never the API key, never the transcript.
3. If the live response shape differs from the contract, adjust
   `src/stt/cloud/GnaniContract.h` (single source of truth: field names,
   endpoint, header names) and the tolerant field lookup in
   `src/stt/cloud/GnaniResponse.cpp`, then re-run `ctest`.

## Retry and total deadline (issue #38)

The transport the providers talk to is not the raw client: `RetryingTransport`
wraps it and adds the retry and deadline policy the providers themselves never
had (a single 429, 5xx or connection reset used to fail the whole utterance,
and `WinHttpSetTimeouts` applies per phase, so a slow transfer could outwait
`stt_timeout_ms`). One wrapper - and one client, one WinHTTP session - serves
every clip of every utterance for the whole run.

- **Retry, exactly once.** After a retryable failure - a Network-kind
  transport error (connection reset et al.) or an HTTP 429/5xx response - the
  wrapper waits a fixed 250 ms (jitter-free; the 429 `Retry-After` header is
  deliberately not parsed) and re-sends the clip once. A retry that fails
  again stands: no third attempt, no per-utterance retry counter. 4xx
  auth/contract responses, Timeout-kind errors and everything unclassified are
  surfaced unretried, so a bad key costs one request, not two. A cancel signal
  suppresses the retry as well (the wrapper rethrows and the provider keeps
  classifying it as Cancelled).
- **Total deadline.** The wrapper is constructed with one utterance-level
  budget - `stt_timeout_ms * (stt_max_clips + 1)` on the Windows wiring - and
  the providers call `BeginUtterance()` at their clip-loop start to re-arm it
  per utterance (a default no-op seam on `IHttpTransport`, so plain clients
  and test fakes never notice). Each Post hands the inner transport
  `min(request.timeout_ms, remaining)` as its timeout, a Post that finds no
  budget left fails as `timeout` before touching the wire, and any attempt
  that comes back after the deadline is converted into a `timeout` failure.
  The budget is spent across ALL clips of the utterance, which is what bounds
  the per-phase client timeouts a slow transfer can drift past. The envelope
  is the pre-#38 worst case plus one request's worth of slack for the retry,
  so no utterance that fit the per-clip budgets regresses; only the
  compounding beyond it is now hard-capped. Honest limit: an in-flight blocking
  transfer cannot be preempted portably - the deadline converts the outcome
  after the fact and the reduced per-request timeout (applied to every WinHTTP
  phase) is what bounds the wait.

Session/connection reuse is the Windows client's half of the fix: one
WinHTTP session for the client's lifetime (created lazily on the first
request, closed in the destructor) instead of session + connection + TLS
handshake per Post; connection and request handles stay per-request, and
WinHTTP's per-session connection pool is what actually reuses the TLS
connection between clips. That TU is Windows-only (never compiled on this
box; it stays G3 zig type-checked clean). Cloud STT on Linux is still
deferred, so no Linux transport is wrapped anywhere - the wrapper is
transport-agnostic and ready for whichever client lands there.

## Cancellation

Cancelling a dictation (Esc while capturing) never reaches the cloud: the
engine drops the recording before transcription starts. Mid-transcription, the
router checks its cancel hook between clips — wired to the app quit flag — and
aborts remaining requests without falling back. Since the 2026-12-21 wave, an
in-flight cloud POST is also abortable mid-request: the providers poll the
R19-2 cancel token (20 ms) and close the transport on cancel, so the request
unwedges as a `cancelled` outcome instead of parking until the timeout. Since
the 2026-12-26 wave (#39) that close is one-closer-guarded in the Windows
client (`src/stt/cloud/CancelGuard.h`, pinned in `lwf_tests`): the watcher
claims the abort before closing, the requesting thread checks the guard before
every call on the request handle, and exactly one side ever closes it — a
cancel can no longer leave later calls using a closed, possibly recycled
handle value. The
per-request timeout still bounds a server that ignores the abort:
`stt_timeout_ms` for Gnani and ElevenLabs,
while Muse enforces an effective-timeout floor of 10 s + 0.5 s per second of
clip audio (capped at 10 minutes), so a long Muse clip can outwait the
configured value (`src/stt/cloud/MuseProvider.cpp`).

## Consent in the app (S5)

The consent gate lives in `src/core/ConsentGate.{h,cpp}`: one function decides
whether cloud is allowed (known provider + `stt_consent_accepted` + a
non-empty key from the provider's environment variable) and returns a
log-safe reason when it is not. The router, `main`, and the settings UI all
read the same verdict, so the config boolean, the wiring, and the UI cannot
drift apart.

Settings > Cloud tab (S5) turns consent into an explicit in-app action: a
provider combo (local / gnani / elevenlabs / muse) and an "I understand; enable cloud
transcription" checkbox that explains what leaving the device means. Changing
either needs a restart. The API key is never entered in the UI - it stays in
the environment. Onboarding keeps pushing local-first; cloud consent is a
deliberate Settings action.

Failed cloud attempts keep a redacted error `detail` in their attempt stats
(server text with the API key masked, auth header values masked by
`lwf::RedactAuthValues` from `src/core/Redact.h`). Detail values are stored
in memory for the local report and tests (RV-FG N3: no GUI consumes them on
this branch — the parked Windows GUI did); log lines still carry only
provider, request
id, status, category, byte counts, and latency.

## Latency and cost model (S6)

`lwf-cloud-bench` (Linux, portable) measures what can be measured without the live API:
WAV encode ~3 ms and request build ~5 ms per 30 s clip, clip splitting a bounded
quiet-point scan of the last 2.5 s of each overflowing clip (~0.4 ms, issue #37), the
router/consent gate sub-0.1 ms, and a round-trip of roughly `clips x (rtt + server_ms)`
through a loopback transport. Numbers and the reading are in `docs/BENCHMARKS.md`; the
server-side half of the equation lands here after the first live run against the
real endpoint. Cost is a formula, not a promise: `audio_hours x price_per_hour`, with the
Muse Voice Transcribe $0.18/h as the one vendor-verified constant so far.

## ElevenLabs Scribe (S7)

`stt_provider="elevenlabs"` routes dictation through ElevenLabs Speech to Text
(Scribe). Contract, verified against the vendor's API reference on 2026-11-04:

- `POST https://api.elevenlabs.io/v1/speech-to-text`, auth header `xi-api-key`,
  key read only from `ELEVENLABS_API_KEY`.
- Multipart fields: `model_id` (default `scribe_v2`), optional `language_code`
  (ISO-639-1/-3; omitted for auto-detect), optional repeated `keyterms` parts
  (each ≤ 50 chars, ≤ 5 words, characters `< > { } [ ] \` rejected by the vendor;
  we cap at 200 like Gnani), and the `file` part (in-memory WAV, same as Gnani).
- Success body: `text` plus `language_code`/`language_probability`/`words`; we
  use `text` only. Errors are classified by the shared HTTP status map (422 →
  invalid_request, 401/403 → auth, 429 → rate_limited, 413 → payload, 5xx →
  server); the documented error shape is `{"detail": {"status", "message"}}`
  and the parser also accepts the string form.
- Fallback, cancellation, empty-transcript, and clip-budget semantics are
  identical to the Gnani provider (same clip loop, same router).

Language handling: `stt_language` is provider-neutral. `sttlang::ElevenLabsLanguageCode`
(`src/stt/cloud/LanguageMap.cpp`) takes the first valid ISO token of the comma
list ("kn,hi" → "kn") and falls back to auto-detect for `auto`, `indic-auto`,
or unknown tokens. `sttlang::MuseLanguageBias` (used in S8) maps codes to the
vendor's language names and expands `indic-auto` to the Indic subset of Muse's
documented 25-language list.

## Meta Muse Voice Transcribe (S8)

`stt_provider="muse"` routes dictation through Meta's Muse Voice Transcribe on
the Meta Model API. Contract, verified against dev.meta.ai/docs/speech-to-text
on 2026-11-04:

- `POST https://api.meta.ai/v1/asr/transcribe`, header `Authorization: Bearer
  <key>`, key read only from `META_MODEL_API_KEY` (a Model API dashboard key).
- Multipart body with exactly two parts: `request` (JSON settings part,
  `Content-Type: application/json`) and `audio` (RIFF/WAV, mono 16-bit PCM at
  16 kHz). The JSON carries `mode: "PUSH_TO_TALK"` (single-turn dictation,
  the vendor default), `model: "muse-voice-transcribe-1.0"`,
  `audioEncoding: "WAV"`, optional `languageBias` (vendor language NAMES) and
  optional `keywords` (vocabulary biasing, capped at 200 by us).
- Vendor caps: audio ≤ 10 minutes and body ≤ 32 MB per request (413/400
  otherwise), so `MuseContract::kMaxClipMs` is 595000 - one clip covers a
  normal dictation and only extreme sessions split. The `stt_max_clips`
  budget therefore only bites past that same boundary (budget × ~10 min of
  audio); when it does, the same `clip_budget_exceeded` failure and local
  fallback apply as for the other providers.
- Success body: `transcript` (complete text in every mode) plus `sessionId`,
  `audioDurationMs`, `turns`; we use `transcript` and record `sessionId` as
  the request id. Failures: 413 → payload_too_large, 400 → invalid_request,
  429 → rate_limited, 5xx → server.
- Language bias: `sttlang::MuseLanguageBias` maps the shared `stt_language`
  value - "kn,hi" → ["Kannada","Hindi"], "indic-auto" → the Indic subset of
  the vendor's documented 25-language list, anything unknown → omitted
  (auto-detect).
- Fallback, cancellation, empty-transcript, key redaction, and clip-budget
  semantics are identical to the other providers.

Vendor pricing note (used by `lwf-cloud-bench`): Muse Voice Transcribe is
documented at $0.18 per audio hour, rounded down to whole seconds; failed and
429-billed requests are not billed.

## Interface mapping vs the original task brief

The brief named files that the rebased codebase solved with the existing
architecture; this is the mapping, so nobody hunts for ghosts:

| Brief | Actual | Where |
|---|---|---|
| `SttTypes.h` | `ISttProvider.h` (SttTranscription, SttAttemptStats) + contract headers | `src/core/ISttProvider.h`, `src/stt/cloud/*Contract.h` |
| `CancelToken.h` | `SttCancelCheck` hook wired to the app quit flag | `src/core/ISttProvider.h`, `SttRouter::SetCancelCheck` |
| `IHttpClient.h` | `IHttpTransport` (Post returns status/headers/body) | `src/stt/cloud/IHttpTransport.h` |
| `SttErrorKind` | `SttErrorCategory` (auth/rate_limited/timeout/network/invalid_request/payload_too_large/server/cancelled) | `src/core/ISttProvider.h` |
| `LanguageMap` | `sttlang::ElevenLabsLanguageCode` / `sttlang::MuseLanguageBias` | `src/stt/cloud/LanguageMap.*` (S7) |
| consent test | `tests/consent_test.cpp` | S5 |
| secrets_redaction test | `tests/secrets_redaction_test.cpp` + provider detail-redaction cases | S5 |
| language_map test | `tests/language_map_test.cpp` | S7 |
| cancel test | cancel cases in every provider test + `stt_router_test` | S3/S7/S8 |
| network_allowlist test | `scripts/check_hygiene.sh --self-test` (plants offenders, asserts they are caught) | S9 |

## What is intentionally not here yet

- The live-API half of the latency numbers and the first real transcription
  per provider (needs the Windows checkpoint, docs/QUESTIONS.md #5).
- Streaming/cloud realtime (Gnani STT v3 and Muse realtime WebSocket) - the
  current scope is one-shot dictation utterances.

## Stage ledger

| Stage | Deliverable | Commit |
|---|---|---|
| Phase 0 | base decision + rebase report | a1d927b..8662441 |
| S0 | live smoke-check basis (offline script lost with the base; the live check is the first real dictation, see above) | fd6fe84 |
| S1 | WavEncoder / MultipartBuilder / ClipSplitter | 5cd6f45 |
| S2 | Gnani request/response/contract + error categories | b6c5e0a |
| S3 | SttRouter with consent gate and cloud-to-local fallback | 91a55ed |
| S4 | WindowsHttpClient + main wiring | e9ee0b6 |
| S5 | ConsentGate, Redact, in-app consent UI | 98b0829 |
| S6 | lwf-cloud-bench latency/cost model | 8928b0c |
| S7 | ElevenLabs provider + LanguageMap | 3df580e |
| S8 | Meta Muse provider | 16b6f51 |
| S9 | documentation pass + hygiene self-test | (this commit) |

### #39 merge notes (recorded for the integrator)

The guarded close in `WindowsHttpClient` guards the eight handle-using call sites in
`Execute` (the request-handle path after `SetHandle`: timeouts, send, receive, both
query-headers steps, data-available, the read loop, and the tail). When the #38
session-per-client restructure merges into this file, drop the session-close lines the
abort/fail paths carry here (the session must survive an aborted request) and keep the
`CancelGuard` claim/close gates, the connection close, and every `abort_check` exactly
as-is.
