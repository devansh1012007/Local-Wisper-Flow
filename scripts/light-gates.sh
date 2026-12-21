#!/bin/bash
# light-gates.sh - the light verification bar for this repository.
#
# Local mirror of the linux-ubuntu-24 job's light portion in
# .github/workflows/ci.yml (the full two-phase LWF_BUILD_FULL leg is NOT
# part of this script - it stays a CI/`full-gates` concern):
#   G1  configure + build, fail on any new warning
#   G2  ctest (light suite)
#   G4  scripts/check_hygiene.sh
#   privacy  scripts/check_no_network.sh
#   smoke    the --smoke banner contract
#   daemon   headless start / SIGHUP reload / SIGTERM exit 0
#
# The follow-up contract (KINK-10 row, docs/PROGRESS.md): after ANY future
# core change, re-run this script plus scripts/le-tsan.sh - that keeps the
# same bar the kink waves established (light gates + TSan 0 reports).
set -euo pipefail
cd "$(dirname "$0")/.."

BUILD=build
LOG=light-gates-build.log
LWF_HOME_DIR=$(mktemp -d /tmp/lwf-light-gates-home.XXXXXX)
DAEMON_PID=""
# R26-4: the EXIT trap must also kill the smoke daemon - removing the temp
# home alone leaked the process when a gate failed after the daemon started.
cleanup() {
    if [ -n "$DAEMON_PID" ]; then
        kill "$DAEMON_PID" 2>/dev/null || true
    fi
    rm -rf "$LWF_HOME_DIR"
}
trap cleanup EXIT

echo "=== G1: configure (core build, platform layer on) ==="
cmake -S . -B "$BUILD" -DCMAKE_BUILD_TYPE=Release

echo "=== G1: build (tee to $LOG; -eo pipefail so a failed build cannot hide) ==="
set -o pipefail
cmake --build "$BUILD" -j"$(nproc)" 2>&1 | tee "$LOG"
set -e

echo "=== G1: warning check ==="
test -s "$LOG"
if grep -iE "warning:" "$LOG" | grep -v "_deps" | grep -vi "deprecat"; then
    echo "FAIL: new warnings in the build" >&2
    exit 1
fi
echo "G1: OK"

echo "=== G2: ctest (light suite) ==="
ctest --test-dir "$BUILD" --output-on-failure
echo "G2: OK"

echo "=== G4: hygiene gate ==="
sh scripts/check_hygiene.sh
echo "G4: OK"

echo "=== privacy: no-network gate ==="
sh scripts/check_no_network.sh
echo "privacy: OK"

echo "=== smoke (L0 banner contract) ==="
out=$(./"$BUILD/local-wisper-flow" --smoke)
echo "$out"
case "$out" in
    *"Local WisperFlow core build:"*) echo "smoke: OK" ;;
    *) echo "FAIL: smoke banner missing" >&2; exit 1 ;;
esac

echo "=== daemon headless smoke (start, SIGHUP, SIGTERM) ==="
LWF_HOME="$LWF_HOME_DIR" ./"$BUILD/local-wisper-flow" --daemon &
pid=$!
DAEMON_PID=$pid
state=0
# R25-5 parity with ci.yml (run 50651274956, 2026-12-20): a loaded cold
# runner missed the old 20s window - poll 300 x 0.2s = 60s instead.
for _ in $(seq 1 300); do
    if grep -qE "daemon (ready|degraded)" "$LWF_HOME_DIR/logs/lwf.log" 2>/dev/null; then state=1; break; fi
    if ! kill -0 $pid 2>/dev/null; then echo "FAIL: daemon exited early" >&2; exit 1; fi
    sleep 0.2
done
if [ "$state" -ne 1 ]; then echo "FAIL: no daemon state line within 60s" >&2; exit 1; fi
kill -HUP $pid
reloaded=0
for _ in $(seq 1 300); do
    if grep -q "config reloaded" "$LWF_HOME_DIR/logs/lwf.log" 2>/dev/null; then reloaded=1; break; fi
    if ! kill -0 $pid 2>/dev/null; then echo "FAIL: daemon exited during reload" >&2; exit 1; fi
    sleep 0.2
done
if [ "$reloaded" -ne 1 ]; then echo "FAIL: no config reloaded line within 60s" >&2; exit 1; fi
kill -TERM $pid
wait $pid
DAEMON_PID=""  # reaped: nothing left for the trap to kill (no recycled-pid kill)
echo "daemon headless smoke: OK"

echo ""
echo "light-gates: ALL GREEN (G1/G2/G4/privacy/smoke/daemon)"
