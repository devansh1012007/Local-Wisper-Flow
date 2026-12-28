#!/bin/sh
# Ubuntu 24.04 dependency installer for the Linux port (plan 2026-11-21,
# change C08; P1-7/UP-N9 hardening). Idempotent: safe to re-run; everything
# already satisfied is a no-op. Run WITHOUT sudo; it elevates only for apt.
#
# Layers:
#   1. build tools + platform libs (X11/Xtst hotkey+injection, ncurses TUI,
#      libnotify-bin for notify-send toasts, clipboard helpers)
#   2. ONNX Runtime (prebuilt, never fetched by cmake) into
#      third_party/onnxruntime for the Silero VAD - SHA-256 pinned below
#   3. silero_vad.onnx model into the user data dir - tag-pinned + SHA-256
#
# P1-7 (audit H11 + UP-N9): downloads go to a private mktemp dir (never a
# predictable /tmp path reused across runs), every artifact is verified
# against a pinned SHA-256 BEFORE extraction/copy, and a wrong hash aborts
# with the partial download deleted. `--self-test` plants a wrong-hash file
# and verifies the abort; run it after any change to this script.

set -eu

# --- pins (P1-7): update together with the date + source ------------------
# ONNXRUNTIME_SHA256 (RESOLVED 2026-12-19, QUESTIONS #10 closed): sha256 of
# onnxruntime-linux-x64-1.20.1.tgz, downloaded from the microsoft/onnxruntime
# GitHub release URL below and hashed in this project's build sandbox on
# 2026-12-19 (6,191,581 bytes; VERSION_NUMBER=1.20.1,
# GIT_COMMIT_ID=5c1b7ccbff7e5141c1da7a9d963d660e5741c319;
# lib/libonnxruntime.so.1.20.1 = 16,559,416 bytes, upstream mtime 2024-11-19).
# Note: the releases API still has no v1.20.1 entry (no published checksum),
# so this artifact hash IS the pin of record. Recompute to re-verify:
#     curl -fSL "${ONNXRUNTIME_URL}" | sha256sum
ONNXRUNTIME_VERSION=1.20.1
ONNXRUNTIME_SHA256="67db4dc1561f1e3fd42e619575c82c601ef89849afc7ea85a003abbac1a1a105"
ONNXRUNTIME_URL="https://github.com/microsoft/onnxruntime/releases/download/v${ONNXRUNTIME_VERSION}/onnxruntime-linux-x64-${ONNXRUNTIME_VERSION}.tgz"

# silero_vad.onnx pinned to tag v6.3 - byte-identical to the mutable
# master file this script used to fetch (git blob f3aa68d9, verified
# 2026-12-01). SHA-256 computed from the tag-pinned official repo URL on
# 2026-12-01 (2,204,103 bytes). Owner confirmation welcome, not required:
# recompute with `curl -fSL "$SILERO_URL" | sha256sum`.
SILERO_URL="https://github.com/snakers4/silero-vad/raw/v6.3/src/silero_vad/data/silero_vad.onnx"
SILERO_SHA256="f6f4407b41e05e277e7f5cfd9b9ae957b1dfe763c6076a934734c0b448e09b31"

# --- helpers (P1-7) --------------------------------------------------------

verify_sha256() {
    # verify_sha256 <file> <expected-sha256> <what>: abort + delete on mismatch
    file="$1"
    expected="$2"
    what="$3"
    actual="$(sha256sum "$file" | cut -d' ' -f1)"
    if [ "$actual" != "$expected" ]; then
        echo "FAIL: $what sha256 mismatch" >&2
        echo "  expected $expected" >&2
        echo "  actual   $actual" >&2
        rm -f "$file"
        exit 1
    fi
    echo "    sha256 verified: $what"
}

download_dir() {
    # Private, unpredictable dir; honors $XDG_RUNTIME_DIR when present
    # (P1-7: no predictable cross-run /tmp cache).
    if [ -n "${XDG_RUNTIME_DIR:-}" ] && [ -d "${XDG_RUNTIME_DIR}" ]; then
        mktemp -d "${XDG_RUNTIME_DIR}/lwf-deps.XXXXXX"
    else
        mktemp -d "${TMPDIR:-/tmp}/lwf-deps.XXXXXX"
    fi
}

# R26-6: a mktemp download dir must never leak - an abort path (curl failure
# under set -e, sha256 mismatch) used to skip the success-path rm -rf.
DL_TMP=""
cleanup_dl() {
    if [ -n "$DL_TMP" ]; then rm -rf "$DL_TMP"; fi
}
trap cleanup_dl EXIT

self_test() {
    # P1-7 red/green evidence harness (pattern: scripts/check_licenses.sh):
    # a planted wrong-hash file must abort (exit 1 + delete), a correct pin
    # must pass and keep the file.
    tdir="$(download_dir)"
    echo "self-test payload, definitely not the real tarball" > "$tdir/planted"
    if (verify_sha256 "$tdir/planted" "0000000000000000000000000000000000000000000000000000000000000000" "planted wrong-hash file") >/dev/null 2>&1; then
        echo "self-test FAIL: a wrong sha256 did not abort" >&2
        rm -rf "$tdir"
        return 1
    fi
    if [ -f "$tdir/planted" ]; then
        echo "self-test FAIL: the mismatched file was not deleted" >&2
        rm -rf "$tdir"
        return 1
    fi
    echo "self-test payload, definitely not the real tarball" > "$tdir/planted2"
    right="$(sha256sum "$tdir/planted2" | cut -d' ' -f1)"
    verify_sha256 "$tdir/planted2" "$right" "planted correct-hash file" >/dev/null
    rm -rf "$tdir"
}

if [ "${1:-}" = "--self-test" ]; then
    self_test
    echo "self-test: OK"
    exit 0
fi

NEED_SUDO=""
if [ "$(id -u)" -ne 0 ]; then
    NEED_SUDO="sudo"
fi

echo "== [1/3] apt packages =="
$NEED_SUDO apt-get update -qq
$NEED_SUDO apt-get install -y --no-install-recommends \
    build-essential cmake ninja-build git \
    libx11-dev libxtst-dev libxi-dev \
    libncurses-dev \
    libcurl4-openssl-dev \
    libdbus-1-dev \
    libnotify-bin \
    wl-clipboard xclip

echo "== [2/3] ONNX Runtime (for the Silero VAD) =="
ONNXRUNTIME_DIR="third_party/onnxruntime"
if [ -f "${ONNXRUNTIME_DIR}/include/onnxruntime_cxx_api.h" ]; then
    echo "    already present: ${ONNXRUNTIME_DIR}"
else
    if [ -z "${ONNXRUNTIME_SHA256}" ]; then
        echo "REFUSING to download ONNX Runtime without a pinned sha256." >&2
        echo "  The pin is empty (owner action required - see the" >&2
        echo "  ONNXRUNTIME_SHA256 comment above and docs/QUESTIONS.md #10)." >&2
        echo "  To pin it yourself, run on any machine that can reach the URL:" >&2
        echo "    curl -fSL ${ONNXRUNTIME_URL} | sha256sum" >&2
        exit 1
    fi
    dl="$(download_dir)"
    DL_TMP="$dl"
    tarball="$dl/onnxruntime-linux-x64-${ONNXRUNTIME_VERSION}.tgz"
    echo "    downloading ${ONNXRUNTIME_URL}"
    # R26-6: --retry 5 --retry-all-errors rides out transient curl failures
    # instead of aborting the whole install run.
    curl -fSL --retry 5 --retry-all-errors "${ONNXRUNTIME_URL}" -o "${tarball}"
    verify_sha256 "${tarball}" "${ONNXRUNTIME_SHA256}" \
        "onnxruntime-linux-x64-${ONNXRUNTIME_VERSION}.tgz"
    mkdir -p "${ONNXRUNTIME_DIR}"
    tar -xzf "${tarball}" -C "${ONNXRUNTIME_DIR}" --strip-components=1
    rm -rf "${dl}"
    DL_TMP=""
    echo "    installed into ${ONNXRUNTIME_DIR}"
fi

echo "== [3/3] silero_vad.onnx =="
DATA_DIR="${LWF_HOME:-${XDG_DATA_HOME:-$HOME/.local/share}/LocalWisperFlow}"
MODELS_DIR="${DATA_DIR}/models"
if [ -f "${MODELS_DIR}/silero_vad.onnx" ]; then
    echo "    already present: ${MODELS_DIR}/silero_vad.onnx"
else
    mkdir -p "${MODELS_DIR}"
    dl="$(download_dir)"
    DL_TMP="$dl"
    tmp_model="$dl/silero_vad.onnx"
    echo "    downloading ${SILERO_URL}"
    curl -fSL --retry 5 --retry-all-errors "${SILERO_URL}" -o "${tmp_model}"
    verify_sha256 "${tmp_model}" "${SILERO_SHA256}" "silero_vad.onnx"
    mv "${tmp_model}" "${MODELS_DIR}/silero_vad.onnx"
    rm -rf "${dl}"
    DL_TMP=""
    echo "    installed into ${MODELS_DIR}/silero_vad.onnx"
fi

echo
echo "All dependencies satisfied. Build with:"
echo "  cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DLWF_BUILD_FULL=ON"
echo "  cmake --build build -j\$(nproc)"
echo "  ctest --test-dir build"
echo
echo "Wayland hotkey (optional, needs re-login once):"
echo "  sudo usermod -aG input \$USER"
