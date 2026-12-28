#!/bin/bash
# G3: zig type-check of the Windows-only adapter TUs (AGENTS.md gate ledger).
#
# Scope: the WIN32-only TUs that need no vendor closure (no whisper/
# llama/imgui headers) - WindowsDownloader, WindowsHotkeyListener,
# WindowsTextInjector, WindowsTray (un-wired
# orphan, checked anyway), FileDialogs, WindowStyles, WindowsHttpClient.
# The studio GUI tree and main.cpp's _WIN32 branch are no longer G3-red:
# the KINK-10 revival (2026-12-28) ports them to the current core, verified
# by the one-off zig sweep in docs/agent-ops/20261228-kink10/zig-sweep.log
# (they need vendor headers - imgui/glfw/miniaudio - so they stay OUT of
# this dependency-free gate's file list; ci.yml's windows-gu leg is their
# repeatable MSVC gate).
#
# zig resolution order:
#   1. $ZIG (if set)             2. zig on PATH
#   3. python3 -m ziglang        (pip install ziglang; 0.17.1 verified)
#
# Verdict rules (as in the 2026-12-19 kink-2 evidence):
#   PASS - zero errors AND zero warnings from the checked TU (the adapter
#          layer is warning-free - keep it that way)
#   FAIL - any "error:" or "warning:" attributed to a src/ path
# zig's bundled mingw-w64 libc noise (paths under ziglang/lib) is not a
# verdict. We use `-c -o /dev/null` (full compile, no link) because zig's
# clang shim does not honor -fsyntax-only; a link would die in the CRT
# assembly and is not what G3 measures.
set -u

ZIG_BIN="${ZIG:-}"
if [ -z "$ZIG_BIN" ]; then
  if command -v zig >/dev/null 2>&1; then
    ZIG_BIN="zig"
  elif python3 -c "import ziglang" >/dev/null 2>&1; then
    ZIG_BIN="python3 -m ziglang"
  else
    echo "G3: no zig found. Either install one on PATH, set \$ZIG, or:" >&2
    echo "     pip install ziglang" >&2
    exit 2
  fi
fi

FLAGS=(-c -o /dev/null -std=c++17 -target x86_64-windows-gnu
       -DWINVER=0x0A00 -D_WIN32_WINNT=0x0A00
       -DNOMINMAX -D_USE_MATH_DEFINES -Isrc)

FILES=(
    src/os/WindowsDownloader.cpp
    src/os/WindowsHotkeyListener.cpp
    src/os/WindowsTextInjector.cpp
    src/os/WindowsTray.cpp
    src/os/FileDialogs.cpp
    src/os/WindowStyles.cpp
    src/stt/cloud/WindowsHttpClient.cpp
)

fail=0
for f in "${FILES[@]}"; do
    err_file=$(mktemp)
    $ZIG_BIN c++ "${FLAGS[@]}" "$f" 2> "$err_file"
    rc=$?
    our_errors=$(grep -cE "^src/.*error:" "$err_file" || true)
    our_warns=$(grep -cE "^src/.*warning:" "$err_file" || true)
    # R26-5: warnings fail the gate too - the header always claimed they
    # were counted, and the 2026-12-20 G3 recheck documented the adapter
    # layer warning-free under zig 0.17.1
    # (docs/agent-ops/20261220-g3-recheck/g3-zig-0.17.1.txt), so the strict
    # condition stays green on the current tree.
    if [ "$rc" -ne 0 ] || [ "$our_errors" -gt 0 ] || [ "$our_warns" -gt 0 ]; then
        echo "G3-FAIL: $f (tu errors=$our_errors, tu warnings=$our_warns, rc=$rc)"
        grep -E "^src/" "$err_file" | grep -E 'error:|warning:' | head -10
        fail=1
    else
        echo "G3-PASS: $f (errors=0, warnings=$our_warns)"
    fi
    rm -f "$err_file"
done

if [ "$fail" -eq 0 ]; then
    echo "G3: all 7 Windows-only adapter TUs compile clean (x86_64-windows-gnu)"
fi
exit "$fail"
