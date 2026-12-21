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

# D-7: sha256 manifest for every artifact fetched into the cache, keyed by
# cache filename. Each hash was computed with sha256sum from a real download
# of the exact URL above on 2026-12-21 (never estimated - AGENTS.md rule).
# Bumping any tag/SHA below requires recomputing the paired hash the same
# way: the verify step aborts on a stale pin instead of trusting old bytes.
# NOTE: the grpc entry hashes the COMMIT archive (grpc-<sha>/ top level, as
# fetched by the R26-1-pinned GRPC_URL); scripts/fetch_deps.ps1 still fetches
# the TAG archive (grpc-1.71.0/ top level), whose bytes differ, and pins its
# own grpc hash in its manifest.
WANT_SHA=(
    "llama-b10603.tar.gz|7a319224f291d4c533e634aa861ed9407f5287d06424212830ff7444db5a578b"
    "grpc-v1.71.0.tar.gz|f82a9a85bb28ebb552c3418efcdb2cc5e85850e3e8c4883303debe08348d3d55"
    "abseil-cpp-4447c7562e3bc702ade25105912dce503f0c4010.tar.gz|df8b3e0da03567badd9440377810c39a38ab3346fa89df077bb52e68e4d61e74"
    "boringssl-c64b8fe.tar.gz|cea4c77cd69279585ea53efa2bb2ae6eb5f31fb39c214213c5b7cdf3c44d7b52"
    "cares-6360e96.tar.gz|bf26e5b25e259911914a85ae847b6d723488adb5af4f8bdeb9d0871a318476e3"
    "protobuf-2d4414f384dc499af113b5991ce3eaa9df6dd931.tar.gz|cf2db029202bb8eb1471b9bae387cc475d15d9e99c547e6906155033f81249a5"
    "re2-0c5616df9c0aaa44c9440d87422012423d91c7d1.tar.gz|05a1960729d1053f170ba1ac52bd442cd47cdfbb95348f935fa1921439a9b80c"
    "zlib-09155eaa2f9270dc4ed1fa13e2b4b2613e6e4851.tar.gz|18337cdb32562003c39d9f7322b9a166ad4abfb2b909566428e11f96d2385586"
)

want_sha() {
    local name="$1" entry
    for entry in "${WANT_SHA[@]}"; do
        if [ "${entry%%|*}" = "$name" ]; then
            echo "${entry#*|}"
            return 0
        fi
    done
    return 1
}

# D-7: verify a cache artifact against the pinned sha256; prints expected vs
# actual on mismatch. Refuses an unpinned name outright - nothing enters the
# build unhashed.
verify_sha() {
    local name="$1" file="$2" want have
    want="$(want_sha "$name" || true)"
    if [ -z "$want" ]; then
        echo "sha256: no pinned hash for $name - refusing" >&2
        return 1
    fi
    have="$(sha256sum "$file" | awk '{print $1}')"
    if [ "$have" != "$want" ]; then
        echo "sha256 mismatch for $name" >&2
        echo "  expected $want" >&2
        echo "  actual   $have" >&2
        return 1
    fi
    return 0
}

fetch() {
    local name="$1" url="$2" want
    # D-7 nit: resolve the pin BEFORE touching the cache or the network -
    # an unpinned name aborts here, whereas the old order refused at the
    # cache-hit check and then still deleted the cached file and
    # re-downloaded before exiting 1. Fetch() in fetch_deps.ps1 already
    # checks the pin first; this matches it.
    want="$(want_sha "$name" || true)"
    if [ -z "$want" ]; then
        echo "sha256: no pinned hash for $name - refusing to fetch" >&2
        exit 1
    fi
    if [ -f "$cache/$name" ]; then
        # D-7: cache hits are re-verified so a corrupted cache is caught and
        # self-healed instead of being fed to the build.
        if verify_sha "$name" "$cache/$name"; then
            echo "have $name (sha256 verified)"
            return 0
        fi
        echo "cached $name does not match the pinned sha256 - discarding; re-downloading" >&2
        rm -f "$cache/$name"
    fi
    echo "downloading $name"
    # R26-1: download to .part, mv into place only on success - a truncated
    # file from an aborted run must never be trusted on existence alone.
    # D-7: verify the .part against the pinned sha256 before the mv promotes
    # it; on mismatch delete the .part and abort, naming the artifact and the
    # expected vs actual hash.
    curl -fL --retry 3 -o "$cache/$name.part" "$url"
    if ! verify_sha "$name" "$cache/$name.part"; then
        rm -f "$cache/$name.part"
        echo "aborting: downloaded $name from $url does not match the pinned sha256" >&2
        exit 1
    fi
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
