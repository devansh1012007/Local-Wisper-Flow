# Benchmarks

`lwf-bench` drives a synthetic 5 s utterance (16 kHz tone+noise word bursts) through the
portable pipeline stages: head/tail silence trim, an STT stage, and the cleanup pipeline
(spoken commands + LLM cleanup + dictionary + snippets). The STT stage on Linux core
builds is a CPU-bound synthetic provider (`workload_units` scales its loop), so these
numbers measure the portable glue and the synthetic proxy, NOT whisper.cpp inference.

Run it:

```sh
./build/lwf-bench [runs] [utterance_seconds] [workload_units]
```

## Measured on this dev box

Hardware: Linux container, gcc 14.2.0 -O2 (Release), 2 vCPU, Intel Xeon. 2026-10-26.

runs=20, utterance=5 s, default workload_units=6:

| stage   | p50 (ms) | p95 (ms) |
|---------|----------|----------|
| trim    | 0.00     | 0.00     |
| stt     | 0.27     | 0.28     |
| cleanup | 0.07     | 0.11     |
| total   | 0.34     | 0.38     |

runs=20, utterance=5 s, workload_units=300 (heavier STT proxy):

| stage   | p50 (ms) | p95 (ms) |
|---------|----------|----------|
| trim    | 0.00     | 0.00     |
| stt     | 13.60    | 13.67    |
| cleanup | 0.10     | 0.20     |
| total   | 13.69    | 13.87    |

Interpretation: the portable pipeline overhead (trim, cleanup text path, engine glue) is
sub-millisecond; the latency budget is dominated by real STT/LLM inference, which must be
measured on Windows with the actual models (whisper ggml-base, qwen 1.5B). Real-hardware
numbers go here once Devansh runs `lwf-bench` and the app on a Windows machine with
`LWF_BUILD_FULL=ON`; the target remains capture-stop to visible text < 1.5 s CPU /
< 0.8 s GPU for a 5 s utterance.

## Cloud STT proxy (lwf-cloud-bench, S6)

`lwf-cloud-bench` measures the offline half of the cloud path with a loopback transport
(no real network): WAV encoding, multipart request build, clip splitting, the full
GnaniProvider round-trip with an injected per-request RTT, and the router/consent-gate
overhead with an instant fake cloud. The server-side inference time is NOT measured -
that needs the live API (checkpoint S0). Run:

```sh
./build/lwf-cloud-bench [runs] [utterance_seconds] [rtt_ms] [price_per_hour]
```

Measured on this dev box (same container as above), 2026-11-04:
runs=10, utterance=30 s, rtt_ms=100, price=0.18:

| stage                | p50 (ms) | p95 (ms) |
|----------------------|----------|----------|
| wav_encode           | 3.10     | 3.40     |
| request_build        | 4.65     | 4.77     |
| clip_split           | 0.00     | 0.00     |
| provider_roundtrip   | 204.31   | 204.41   |
| router_gate_overhead | 0.00     | 0.00     |

clips=2 (the synthetic utterance has a silence boundary near 15 s), ~469 KB sent per
clip. Reading: client-side work is ~8 ms per 30 s clip; the round-trip is dominated by
`clips x rtt` (2 x 100 ms here) plus real server time. A 5-minute dictation at 29.5 s
clips is ~11 sequential requests, so per-clip latency matters more than encoding.

2026-12-26 (issue #37): `ClipSplitter` no longer cuts on a fixed stride - when a clip
would overflow the cap it scans the last 2.5 s before the cap point for the quietest
100 ms span. Re-measured on this box, same parameters: `clip_split` p50 0.36 ms /
p95 0.37 ms for one cut on a 30 s utterance - no longer exactly 0.00 but still noise
next to the round-trip. The rows above are the pre-#37 record.

Cost model (formula, not a quote): `cost = audio_hours x price_per_hour`. With the
verified Muse Voice Transcribe price of $0.18 per audio hour (Meta Model API pricing
page, 2026-11-04), a 30 s utterance costs $0.0015 and 1000 audio hours cost $180.
Gnani and ElevenLabs pricing is not modeled here - pass a price_per_hour value from
the vendor's current page when comparing providers.

## DSP stage (lwf-dsp-bench, issue #50)

`lwf-dsp-bench` measures the opt-in local DSP stage (spectral noise suppression +
AGC, `src/audio/Dsp.h`) on deterministic synthetic signals: speech-like
amplitude-modulated 3-tone bursts (350 ms on / 150 ms off) mixed with band-shaped
noise (one-pole ~800 Hz lowpass + ~250 Hz highpass, fan-like) plus a white floor,
LCG-seeded so every table is byte-reproducible. SNR is the segmental proxy
(burst-region RMS / gap-region RMS of the same signal, before vs after); the noise
cut and speech keep columns are that delta's two halves. Run:

```sh
./build/lwf-dsp-bench [seconds]
```

Measured on this dev box (same container as above), 2026-12-26, seconds=8:

| input SNR (dB) | strength | SNR in (dB) | SNR out (dB) | delta (dB) | noise cut (dB) | speech keep (dB) |
|----------------|----------|-------------|--------------|------------|----------------|------------------|
| 0              | 25       | 2.11        | 3.46         | +1.35      | 6.41           | -5.07            |
| 0              | 60       | 2.11        | 4.01         | +1.90      | 8.19           | -6.28            |
| 0              | 100      | 2.11        | 4.56         | +2.45      | 9.72           | -7.28            |
| 5              | 25       | 3.74        | 4.67         | +0.93      | 4.78           | -3.85            |
| 5              | 60       | 3.74        | 4.89         | +1.15      | 5.80           | -4.66            |
| 5              | 100      | 3.74        | 5.08         | +1.34      | 6.65           | -5.31            |
| 10             | 25       | 5.05        | 5.20         | +0.15      | 3.43           | -3.28            |
| 10             | 60       | 5.05        | 5.18         | +0.14      | 4.07           | -3.94            |
| 10             | 100      | 5.05        | 5.21         | +0.17      | 4.64           | -4.48            |

AGC level ride (target peak 0.20, max gain 8x, the settled follower gain):

| input peak | output peak | settled gain |
|------------|-------------|--------------|
| 0.02       | 0.072       | 4.56         |
| 0.05       | 0.113       | 2.88         |
| 0.20       | 0.227       | 1.44         |
| 0.80       | 0.634       | 1.00         |

Per-call latency, 60 s of audio through the full stage (suppression + AGC):

| chunk | p50 (us) | p95 (us) | p99 (us) | max (us) | flush (us) |
|-------|----------|----------|----------|----------|------------|
| 512   | 27.2     | 31.2     | 35.3     | 49.7     | 12.2       |
| 480   | 27.0     | 30.6     | 34.4     | 59.4     | 14.0       |

p99 at a 512-sample callback is 0.11% of the 32 ms real-time budget, so the stage
is safe to run per audio callback. Determinism check: identical byte-for-byte
across runs; count contract: 64000 in -> 64000 out (Flush drains the 256-sample
emission lag).

Interpretation, honestly stated:

- The SNR delta is positive at every grid point and grows with strength and with
  dirtier input (where there is more floor to remove), which is what spectral
  subtraction is for. The speech-keep column is negative - the stage trades some
  speech energy for the noise cut, worst at 0 dB input SNR (~5-7 dB speech for
  6-10 dB noise). That is the classic subtraction trade-off, not a win to hide.
- The segmental RMS proxy is a signal-level measurement, NOT a perceptual or
  transcription-quality claim. A measured WORD ERROR RATE improvement on noisy
  speech - the "done when" of issue #50 - needs a labeled speech corpus plus a
  live STT run; this repo vendors neither, so no WER number is claimed anywhere.
  That measurement is the documented follow-up gate before either flag is ever
  enabled by default.
- Stationary noise is the target (fans, hum, room tone). Sharp transients
  (keyboard clacks) are only partially reduced; an RNNoise-class model is the
  documented follow-up for those, deliberately not vendored here.
