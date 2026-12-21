#!/usr/bin/env bash
set -euo pipefail

root="$(cd "$(dirname "$0")/.." && pwd)"
cache="$root/_deps-cache"
mkdir -p "$cache"

GRPC_TAG="v1.71.0"
# R26-1: GitHub tag refs are mutable - a moved v1.71.0 tag would silently
# change the fetched tree. Fetch by the commit SHA the tag pointed at when
# pinned (resolved 2026-12-21 via
#   git ls-remote https://github.com/grpc/grpc refs/tags/v1.71.0
# v1.71.0 is a lightweight tag, so that SHA IS the commit; the API equivalent
# is `curl https://api.github.com/repos/grpc/grpc/git/ref/tags/v1.71.0`).
# The cache filename keeps the tag name; the tag only names the pin.
GRPC_COMMIT="4e9357bca1408596663a218c0c608a4c0560a867"
LLAMA_TAG="b10603"
LLAMA_URL="${LLAMA_URL:-https://github.com/ggml-org/llama.cpp/archive/refs/tags/${LLAMA_TAG}.tar.gz}"
GRPC_URL="${GRPC_URL:-https://github.com/grpc/grpc/archive/${GRPC_COMMIT}.tar.gz}"

DEPS=(
    "abseil-cpp-4447c7562e3bc702ade25105912dce503f0c4010.tar.gz|https://github.com/abseil/abseil-cpp/archive/4447c7562e3bc702ade25105912dce503f0c4010.tar.gz|abseil-cpp"
    "boringssl-c64b8fe.tar.gz|https://github.com/google/boringssl/archive/c64b8fe.tar.gz|boringssl-with-bazel"
    "cares-6360e96.tar.gz|https://github.com/c-ares/c-ares/archive/6360e96.tar.gz|cares/cares"
    "protobuf-2d4414f384dc499af113b5991ce3eaa9df6dd931.tar.gz|https://github.com/protocolbuffers/protobuf/archive/2d4414f384dc499af113b5991ce3eaa9df6dd931.tar.gz|protobuf"
    "re2-0c5616df9c0aaa44c9440d87422012423d91c7d1.tar.gz|https://github.com/google/re2/archive/0c5616df9c0aaa44c9440d87422012423d91c7d1.tar.gz|re2"
    "zlib-09155eaa2f9270dc4ed1fa13e2b4b2613e6e4851.tar.gz|https://github.com/madler/zlib/archive/09155eaa2f9270dc4ed1fa13e2b4b2613e6e4851.tar.gz|zlib"
)

fetch() {
    local name="$1" url="$2"
    if [ -f "$cache/$name" ]; then
        echo "have $name"
        return 0
    fi
    echo "downloading $name"
    # R26-1: download to .part, mv into place only on success - a truncated
    # file from an aborted run must never be trusted on existence alone.
    # (Full sha256 manifest for the cache = deferred follow-up D-7.)
    curl -fL --retry 3 -o "$cache/$name.part" "$url"
    mv "$cache/$name.part" "$cache/$name"
}

fetch "llama-${LLAMA_TAG}.tar.gz" "$LLAMA_URL"
fetch "grpc-${GRPC_TAG}.tar.gz" "$GRPC_URL"
for entry in "${DEPS[@]}"; do
    IFS='|' read -r name url _ <<< "$entry"
    fetch "$name" "$url"
done

if [ -f "$cache/grpc-${GRPC_TAG}-full.tar.gz" ]; then
    # R26-1: existence alone is not trust - validate the cached bundle is a
    # readable gzip tarball before honoring it; discard + rebuild when not.
    if tar -tzf "$cache/grpc-${GRPC_TAG}-full.tar.gz" >/dev/null 2>&1; then
        echo "have grpc-${GRPC_TAG}-full.tar.gz (tar -tzf verified)"
        exit 0
    fi
    echo "discarding corrupt grpc-${GRPC_TAG}-full.tar.gz (tar -tzf failed); rebuilding" >&2
    rm -f "$cache/grpc-${GRPC_TAG}-full.tar.gz"
fi

echo "building grpc-${GRPC_TAG}-full.tar.gz"
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
tar -xzf "$cache/grpc-${GRPC_TAG}.tar.gz" -C "$work"
# The commit-pinned archive (R26-1) extracts to grpc-<sha>, a tag archive to
# grpc-<tag> - derive the top-level dir the same way the DEPS loop does.
grpc_dir="$work/$(tar -tzf "$cache/grpc-${GRPC_TAG}.tar.gz" 2>/dev/null | head -1 | cut -d/ -f1 || true)"
for entry in "${DEPS[@]}"; do
    IFS='|' read -r name _ target <<< "$entry"
    tar -xzf "$cache/$name" -C "$work"
    src_dir="$(tar -tzf "$cache/$name" 2>/dev/null | head -1 | cut -d/ -f1 || true)"
    mkdir -p "$grpc_dir/third_party/$(dirname "$target")"
    rm -rf "$grpc_dir/third_party/$target"
    mv "$work/$src_dir" "$grpc_dir/third_party/$target"
done
tar -czf "$cache/grpc-${GRPC_TAG}-full.tar.gz" -C "$grpc_dir" .
echo "wrote $cache/grpc-${GRPC_TAG}-full.tar.gz"
