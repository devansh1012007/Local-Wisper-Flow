#!/bin/bash
# le-tsan.sh - the ThreadSanitizer verification bar (Lane LE acceptance
# infrastructure, P1-5).
#
# Local mirror of the tsan-ubuntu-24 job in .github/workflows/ci.yml:
#   1. configure + build with -fsanitize=thread into build-tsan
#   2. ctest (G2 under TSan)
#   3. daemon headless smoke (start / SIGHUP reload / SIGTERM) under TSan -
#      the SIGHUP-reload race baseline of record
#   4. fail on ANY collected race report (races are findings, not noise)
#
# The follow-up contract (KINK-10 row, docs/PROGRESS.md): after ANY future
# core change, re-run this script plus scripts/light-gates.sh - that keeps
# the same bar the kink waves established (light gates + TSan 0 reports).
#
# TSAN_OPTIONS note: exitcode (NO underscore - exit_code is silently
# ignored) keeps the suite running so every race is collected before the
# final count fails the run; log_path records every report to a file
# because ctest only prints the output of FAILING tests.
set -euo pipefail
cd "$(dirname "$0")/.."

BUILD=build-tsan
REPORTS=$(mktemp -d /tmp/lwf-tsan-reports.XXXXXX)
LWF_HOME_DIR=$(mktemp -d /tmp/lwf-tsan-home.XXXXXX)
DAEMON_PID=""
# R26-4: the EXIT trap must also kill the smoke daemon - removing the temp
# dirs alone leaked the process when a step failed after the daemon started.
cleanup() {
    if [ -n "$DAEMON_PID" ]; then
        kill "$DAEMON_PID" 2>/dev/null || true
    fi
    rm -rf "$REPORTS" "$LWF_HOME_DIR"
}
trap cleanup EXIT

export TSAN_OPTIONS="halt_on_error=0 exitcode=0 log_path=$REPORTS/suite"

echo "=== configure (TSan build) ==="
# W10-9: -O1 must land in CMAKE_CXX_FLAGS_RELWITHDEBINFO, not
# CMAKE_CXX_FLAGS - CMake composes ${CMAKE_CXX_FLAGS} BEFORE
# ${CMAKE_CXX_FLAGS_<CONFIG>}, so RelWithDebInfo's default "-O2 -g -DNDEBUG"
# appended after it and silently won (final -O2). Overriding the per-config
# variable makes the effective opt level -O1, TSan's documented
# recommendation, while keeping the rest of the default config semantics.
cmake -S . -B "$BUILD" -DCMAKE_BUILD_TYPE=RelWithDebInfo \
      -DCMAKE_CXX_FLAGS="-fsanitize=thread -fPIE -g" \
      -DCMAKE_CXX_FLAGS_RELWITHDEBINFO="-O1 -g -DNDEBUG" \
      -DCMAKE_EXE_LINKER_FLAGS="-fsanitize=thread -pie"

echo "=== build ==="
cmake --build "$BUILD" -j"$(nproc)"

echo "=== test (G2 under TSan) ==="
ctest --test-dir "$BUILD" --output-on-failure

echo "=== daemon headless smoke (start, SIGHUP, SIGTERM, under TSan) ==="
if [ ! -x ./"$BUILD/local-wisper-flow" ]; then
    echo "FAIL: no TSan binary - build failed; cannot smoke" >&2
    exit 1
fi
TSAN_OPTIONS="halt_on_error=0 exitcode=0 log_path=$REPORTS/daemon" \
    LWF_HOME="$LWF_HOME_DIR" \
    ./"$BUILD/local-wisper-flow" --daemon > "$LWF_HOME_DIR/console.log" 2>&1 &
pid=$!
DAEMON_PID=$pid
state=0
# R25-5 parity with ci.yml (run 50651274956, 2026-12-20) + the TSan 5-15x
# startup slowdown noted in this script's header: poll 300 x 0.2s = 60s
# instead of the old 20s window.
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
echo "daemon headless smoke (TSan): OK"

echo "=== TSan findings (fail on any race) ==="
count_reports() {
    if [ -f "$1" ]; then
        grep -c "WARNING: ThreadSanitizer" "$1" || true
    else
        echo 0
    fi
}
suite_total=0
daemon_total=0
for f in "$REPORTS"/suite.*; do
    [ -f "$f" ] || continue
    n=$(count_reports "$f")
    suite_total=$((suite_total + n))
    echo "$f: $n report(s)"
done
for f in "$REPORTS"/daemon.*; do
    [ -f "$f" ] || continue
    n=$(count_reports "$f")
    daemon_total=$((daemon_total + n))
    echo "$f: $n report(s)"
done
total=$((suite_total + daemon_total))
echo "TSan race reports: suite=$suite_total daemon=$daemon_total total=$total"
if [ "$total" -ne 0 ]; then
    echo "===== full TSan reports follow ====="
    cat "$REPORTS"/suite.* "$REPORTS"/daemon.* 2>/dev/null || true
    echo "FAIL: ThreadSanitizer reported $total race(s) (suite=$suite_total, daemon=$daemon_total)" >&2
    exit 1
fi
echo "TSan findings: none"
echo ""
echo "le-tsan: GREEN (suite + daemon smoke, 0 race reports)"
