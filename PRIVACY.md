# Privacy

Local WisperFlow collects nothing. There is no telemetry, no analytics, no crash
upload, no account.

## What stays on this machine

- Your audio: captured and transcribed locally by whisper. Never written to
  disk by the audio path (enforced by a CI gate, `check_no_network.sh`).
  When both speech providers fail, the engine keeps that recording in
  memory (RAM only, never a file, never logged, bounded to one clip of at
  most `max_recording_ms`) so `--trigger retry` can recover it; the clip
  vanishes on a successful retry, on the next failed dictation, or when
  the engine stops.
- Your text: history, dictionary, snippets, stats - all files live under
  `%APPDATA%\LocalWisperFlow` on your machine. Deleting them removes every trace
  (the uninstaller asks).
- Crash reports: written to `%APPDATA%\LocalWisperFlow\logs\` as plain text. They
  contain version info and a log tail, never transcripts or keys, and never
  leave your machine unless you attach them to a bug report yourself.

## What can leave this machine (only if you opt in)

| Feature | What is sent | Where | How to enable |
|---|---|---|---|
| Cloud speech-to-text (Gnani / ElevenLabs / Muse) | the recorded audio clip, the words in your personal dictionary (up to 200, sent as recognition hints - set `stt_cloud_dictionary_off` to send audio only), language hint, your API key | the provider you chose | Settings > Cloud: accept the consent notice AND set the provider's key in the environment (`GNANI_API_KEY` / `ELEVENLABS_API_KEY` / `META_MODEL_API_KEY` - the app never stores keys) |
| LLM cleanup via OpenRouter | the dictated text (not audio), your API key | openrouter.ai | Settings > Cleanup: choose OpenRouter, accept consent, set `OPENROUTER_API_KEY` in the environment (never stored) |

Both paths are OFF by default, require two explicit actions (consent + key),
and fall back to local processing on failure. When they fail, the error text
is redacted before it is stored or shown.

## Network traffic summary

With every cloud option off, the app performs no network requests at all -
except one: an explicit, user-initiated "Check for updates" (no automatic
check exists; the in-app surface is parked with the Windows GUI, KINK-10).
That check fetches a small version
file from GitHub; it sends no identifying information and downloads nothing
by itself. The model download (first run or Settings > Models) fetches the
weights you choose, verifies them against pinned SHA-256 hashes, and is also
an explicit action.

## Model downloads

The speech and language models listed in `models.json` are pinned by SHA-256.
A download whose hash does not match is refused and deleted. Model files come
from the official sources listed in `NOTICE.md`.
