#!/bin/bash
# gxx-analyzer-wrapper.sh - temporary compiler wrapper for the 2026-12-20
# static-analysis sweep (UP-SA1). NOT part of the build; passed on the
# command line as -DCMAKE_CXX_COMPILER for the build-analyzer/ tree only.
# A copy of this exact script ran as /tmp/lwf-sa-wrapper/g++-analyzer.
#
# Purpose: run gcc's -fanalyzer plus the strict-warning set ONLY on this
# project's own translation units (src/, tests/, bench/ under the worktree
# root), while the FetchContent dependencies (build*/_deps/ nlohmann_json,
# doctest) compile with the plain toolchain - the sweep must not analyze
# third-party code.
#
# Behavior: if the command line names a project source file, the analyzer
# flags are inserted immediately BEFORE the first source file (gcc applies
# warning options positionally); otherwise the command passes through
# untouched (link invocations, CMake compiler-identification probes, dep
# TUs).
#
# NO_ANALYZER blocklist: TUs excluded from -fanalyzer only (they still get
# the full strict-warning set). Three reasons, all compiler-side, not code
# defects: (a) gcc 14.2 -fanalyzer path-explodes on the libstdc++ <regex>
# template machinery - cc1plus OOM-killed at >3.4 GB RSS on this 3 GB box
# (evidence: analyzer-build-attempt{1,2,3}*.txt); (b) gcc 14.2 -fanalyzer
# hits a segmentation-fault ICE (reproduced 1.6 s in, 254 MB - not OOM) on
# HotkeyBinding.cpp; the same TU compiles clean with -Wall -Wextra
# -Wpedantic -Wconversion -Wshadow; (c) the same segfault-ICE class on
# src/os/LinuxHotkeyEvdev.cpp (solo -j1 run, no memory pressure involved;
# the TU compiles clean with the warn-only set). Every exclusion is
# reported in triage.md.
set -eu

LWF_SA_ROOT="/home/z/my-project/lwf-wt-sa"
ANALYZER_FLAGS="-fanalyzer -fanalyzer-verbosity=1 -Wno-analyzer-malloc-leak -Wall -Wextra -Wpedantic -Wconversion -Wshadow"
WARN_ONLY_FLAGS="-Wall -Wextra -Wpedantic -Wconversion -Wshadow"

NO_ANALYZER_TUS=(
    "/home/z/my-project/lwf-wt-sa/src/core/SettingsStore.cpp"
    "/home/z/my-project/lwf-wt-sa/src/core/HotkeyBinding.cpp"
    "$LWF_SA_ROOT/src/core/AppContextResolver.cpp"
    "$LWF_SA_ROOT/src/os/LinuxHotkeyEvdev.cpp"
    "$LWF_SA_ROOT/tests/consent_test.cpp"
    "$LWF_SA_ROOT/tests/gnani_provider_test.cpp"
    "$LWF_SA_ROOT/tests/stt_router_test.cpp"
    "$LWF_SA_ROOT/tests/elevenlabs_provider_test.cpp"
    "$LWF_SA_ROOT/tests/language_map_test.cpp"
    "$LWF_SA_ROOT/tests/muse_provider_test.cpp"
    "$LWF_SA_ROOT/tests/test_hotkey.cpp"
    "$LWF_SA_ROOT/tests/test_dictionary.cpp"
    "$LWF_SA_ROOT/tests/test_textdiff.cpp"
    "$LWF_SA_ROOT/tests/test_statsstore.cpp"
    "$LWF_SA_ROOT/tests/test_linux_hotkey_x11.cpp"
)

# Is this invocation compiling one of OUR translation units?
is_project_tu() {
    local a="$1"
    case "$a" in
        "$LWF_SA_ROOT"/src/*.cpp|"$LWF_SA_ROOT"/src/*.cc|"$LWF_SA_ROOT"/src/*.cxx|"$LWF_SA_ROOT"/src/*.c|\
        "$LWF_SA_ROOT"/tests/*.cpp|"$LWF_SA_ROOT"/tests/*.cc|"$LWF_SA_ROOT"/tests/*.c|\
        "$LWF_SA_ROOT"/bench/*.cpp|"$LWF_SA_ROOT"/bench/*.cc|"$LWF_SA_ROOT"/bench/*.c)
            return 0 ;;
    esac
    return 1
}

use_analyzer() {
    local a="$1" tu
    for tu in "${NO_ANALYZER_TUS[@]}"; do
        if [ "$a" = "$tu" ]; then return 1; fi
    done
    return 0
}

first_tu=""
hit=0
for a in "$@"; do
    if is_project_tu "$a"; then
        hit=1
        first_tu="$a"
        break
    fi
done

if [ "$hit" -eq 0 ]; then
    exec g++ "$@"
fi

# Insert the flags right before the first source-file argument.
if use_analyzer "$first_tu"; then
    FLAGS="$ANALYZER_FLAGS"
else
    FLAGS="$WARN_ONLY_FLAGS"
fi
args=()
inserted=0
for a in "$@"; do
    if [ "$inserted" -eq 0 ] && is_project_tu "$a"; then
        # shellcheck disable=SC2086 # FLAGS is a fixed word list
        args+=($FLAGS)
        inserted=1
    fi
    args+=("$a")
done
exec g++ "${args[@]}"
