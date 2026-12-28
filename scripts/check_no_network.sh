#!/bin/sh
# Privacy gate (E4): the app is offline by default. Network APIs live in
# exactly four places (the two explicit model downloaders - Windows and
# Linux - and the two cloud STT HTTP transports - the WinHTTP client on
# Windows, issue #55's libcurl client on Linux; the fifth, the optional gRPC
# inference client, was removed with issue #42); cloud endpoint names live
# only under src/stt/cloud/; file-write APIs are banned in the
# audio/stt/vad/llm code and in all of core except the text stores.

# R26-3: anchor to the repo root so the `src` greps below can never run
# vacuously green from another directory (mirrors check_licenses.sh).
cd "$(dirname "$0")/.." || exit 1

status=0
fail() {
    echo "FAIL: $1"
    echo "$2"
    status=1
}

network_hits=$(grep -rniE 'winhttp|wininet|wsastartup|wsasocket|internetopen|getaddrinfo|curl_(easy|multi)_(init|setopt)|urlopen' src --include='*.cpp' --include='*.h' 2>/dev/null | grep -vE '^(src/os/WindowsDownloader\.(cpp|h):|src/os/LinuxDownloader\.(cpp|h):|src/stt/cloud/WindowsHttpClient\.(cpp|h):|src/stt/cloud/CurlHttpClient\.(cpp|h):)' || true)
if [ -n "$network_hits" ]; then
    fail "network APIs outside the allowlist (WindowsDownloader, LinuxDownloader, WindowsHttpClient, CurlHttpClient)" "$network_hits"
fi

# D-4 (P2-2, FR-03): src/os/LinuxDownloader.cpp is allowlisted because the
# explicit `model install` / `setup` flow downloads pinned model files with
# sha256 verification, logging the host before contact. src/stt/cloud/
# CurlHttpClient.cpp (issue #55) is the libcurl twin of the WinHTTP client
# in this same directory: the consent-gated cloud STT transport. Together
# with those two downloaders they are the ONLY four network surfaces; the
# app is offline otherwise. Any other network API in src/os/ or src/stt/
# stays a gate failure.

endpoint_hits=$(grep -rnE 'api\.(vachana\.ai|elevenlabs\.io|meta\.ai)' src --include='*.cpp' --include='*.h' 2>/dev/null | grep -v '^src/stt/cloud/' || true)
if [ -n "$endpoint_hits" ]; then
    fail "cloud endpoints outside src/stt/cloud/" "$endpoint_hits"
fi

write_hits=$(grep -rnE 'ofstream|fopen|freopen|CreateFile\(' src/audio src/vad src/llm --include='*.cpp' --include='*.h' 2>/dev/null || true)
if [ -n "$write_hits" ]; then
    fail "file-write APIs in audio/vad/llm (audio must never touch disk)" "$write_hits"
fi

# Core text-store write allowlist (UP-B1). Per-file justification:
#   AtomicFile.cpp      - shared atomic temp-write helper for the JSON stores
#   ApiKeyStore.cpp     - api_keys.json secrets store (env-sourced values only)
#   CrashReporter.cpp   - crash-<ts>.txt incident reports
#   DictionaryStore.cpp - dictionary.json personal dictionary
#   HistoryStore.cpp    - history.jsonl transcript history
#   Log.cpp             - logs/lwf.log application log
#   SettingsStore.cpp   - config.json settings
#   StatsStore.cpp      - stats.json local usage counters (never leave the box)
#   TransformStore.cpp  - transforms.json user transforms
core_write_hits=$(grep -rnE 'ofstream|fopen|freopen|CreateFile\(' src/core src/stt --include='*.cpp' --include='*.h' 2>/dev/null | grep -vE '^(src/core/(ApiKeyStore|AtomicFile|CrashReporter|DictionaryStore|HistoryStore|Log|SettingsStore|StatsStore|TransformStore)\.cpp:)' || true)
if [ -n "$core_write_hits" ]; then
    fail "file-write APIs outside the text stores and log" "$core_write_hits"
fi

if [ "$status" -eq 0 ]; then
    echo "no-network: OK"
fi
exit $status
