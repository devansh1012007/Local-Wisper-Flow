$ErrorActionPreference = "Stop"

$root = Split-Path -Parent $PSScriptRoot
$cache = Join-Path $root "_deps-cache"
New-Item -ItemType Directory -Force -Path $cache | Out-Null

$grpcTag = "v1.71.0"
# R26-1: GitHub tag refs are mutable - a moved v1.71.0 tag would silently
# change the fetched tree. Fetch by the commit SHA the tag pointed at when
# pinned (resolved 2026-12-21; see scripts/fetch_deps.sh for the resolution
# commands). The cache filename keeps the tag name; the tag only names the pin.
$grpcCommit = "4e9357bca1408596663a218c0c608a4c0560a867"
$llamaTag = "b10603"
$llamaUrl = $env:LLAMA_URL
if (-not $llamaUrl) {
    $llamaUrl = "https://github.com/ggml-org/llama.cpp/archive/refs/tags/$llamaTag.tar.gz"
}
$grpcUrl = $env:GRPC_URL
if (-not $grpcUrl) {
    $grpcUrl = "https://github.com/grpc/grpc/archive/$grpcCommit.tar.gz"
}

$deps = @(
    @{ name = "abseil-cpp-4447c7562e3bc702ade25105912dce503f0c4010.tar.gz"; url = "https://github.com/abseil/abseil-cpp/archive/4447c7562e3bc702ade25105912dce503f0c4010.tar.gz"; target = "abseil-cpp" },
    @{ name = "boringssl-c64b8fe.tar.gz"; url = "https://github.com/google/boringssl/archive/c64b8fe.tar.gz"; target = "boringssl-with-bazel" },
    @{ name = "cares-6360e96.tar.gz"; url = "https://github.com/c-ares/c-ares/archive/6360e96.tar.gz"; target = "cares/cares" },
    @{ name = "protobuf-2d4414f384dc499af113b5991ce3eaa9df6dd931.tar.gz"; url = "https://github.com/protocolbuffers/protobuf/archive/2d4414f384dc499af113b5991ce3eaa9df6dd931.tar.gz"; target = "protobuf" },
    @{ name = "re2-0c5616df9c0aaa44c9440d87422012423d91c7d1.tar.gz"; url = "https://github.com/google/re2/archive/0c5616df9c0aaa44c9440d87422012423d91c7d1.tar.gz"; target = "re2" },
    @{ name = "zlib-09155eaa2f9270dc4ed1fa13e2b4b2613e6e4851.tar.gz"; url = "https://github.com/madler/zlib/archive/09155eaa2f9270dc4ed1fa13e2b4b2613e6e4851.tar.gz"; target = "zlib" }
)

# D-7: sha256 manifest for every artifact fetched into the cache (same pins
# as scripts/fetch_deps.sh; hashes computed with Get-FileHash from a real
# download of the exact URL above on 2026-12-21 - never estimated, AGENTS.md
# rule). Bumping a tag/SHA requires recomputing the paired hash the same way.
# NOTE: this script and scripts/fetch_deps.sh now fetch the SAME grpc
# archive: the R26-1 commit-pinned URL (top-level dir grpc-<sha>/), same
# bytes, same pinned hash below. The windows CI run this alignment needed
# exists - .github/workflows/ci.yml and .github/workflows/release.yml both
# run this script on push.
$wantSha = @{
    "llama-b10603.tar.gz" = "7a319224f291d4c533e634aa861ed9407f5287d06424212830ff7444db5a578b";
    "grpc-v1.71.0.tar.gz" = "f82a9a85bb28ebb552c3418efcdb2cc5e85850e3e8c4883303debe08348d3d55";
    "abseil-cpp-4447c7562e3bc702ade25105912dce503f0c4010.tar.gz" = "df8b3e0da03567badd9440377810c39a38ab3346fa89df077bb52e68e4d61e74";
    "boringssl-c64b8fe.tar.gz" = "cea4c77cd69279585ea53efa2bb2ae6eb5f31fb39c214213c5b7cdf3c44d7b52";
    "cares-6360e96.tar.gz" = "bf26e5b25e259911914a85ae847b6d723488adb5af4f8bdeb9d0871a318476e3";
    "protobuf-2d4414f384dc499af113b5991ce3eaa9df6dd931.tar.gz" = "cf2db029202bb8eb1471b9bae387cc475d15d9e99c547e6906155033f81249a5";
    "re2-0c5616df9c0aaa44c9440d87422012423d91c7d1.tar.gz" = "05a1960729d1053f170ba1ac52bd442cd47cdfbb95348f935fa1921439a9b80c";
    "zlib-09155eaa2f9270dc4ed1fa13e2b4b2613e6e4851.tar.gz" = "18337cdb32562003c39d9f7322b9a166ad4abfb2b909566428e11f96d2385586"
}

function Get-Sha256([string]$path) {
    (Get-FileHash -Algorithm SHA256 -Path $path).Hash.ToLowerInvariant()
}

function Fetch([string]$name, [string]$url) {
    $want = $wantSha[$name]
    if (-not $want) {
        throw "sha256: no pinned hash for $name - refusing to fetch"
    }
    $path = Join-Path $cache $name
    if (Test-Path $path) {
        # D-7: cache hits are re-verified so a corrupted cache is caught and
        # self-healed instead of being fed to the build.
        if ((Get-Sha256 $path) -eq $want) {
            Write-Host "have $name (sha256 verified)"
            return
        }
        Write-Host "cached $name does not match the pinned sha256 - discarding; re-downloading"
        Remove-Item -Force $path
    }
    Write-Host "downloading $name"
    # D-7: download to .part, verify against the pinned sha256, and only then
    # promote into the cache; on mismatch delete the .part and abort, naming
    # the artifact and the expected vs actual hash.
    $part = "$path.part"
    Invoke-WebRequest -Uri $url -OutFile $part -MaximumRetryCount 3
    $have = Get-Sha256 $part
    if ($have -ne $want) {
        Remove-Item -Force $part
        throw ("aborting: sha256 mismatch for {0}`n  expected {1}`n  actual   {2}`n  url      {3}" -f $name, $want, $have, $url)
    }
    Move-Item -Force $part $path
}

Fetch "llama-$llamaTag.tar.gz" $llamaUrl
Fetch "grpc-$grpcTag.tar.gz" $grpcUrl
foreach ($dep in $deps) {
    Fetch $dep.name $dep.url
}

$fullTarball = Join-Path $cache "grpc-$grpcTag-full.tar.gz"
if (Test-Path $fullTarball) {
    # R26-1 parity with fetch_deps.sh: existence alone is not trust -
    # validate the cached bundle is a readable gzip tarball before
    # honoring it; discard + rebuild when not.
    $null = tar -tzf $fullTarball
    if ($LASTEXITCODE -eq 0) {
        Write-Host "have grpc-$grpcTag-full.tar.gz (tar -tzf verified)"
        exit 0
    }
    Write-Host "discarding corrupt grpc-$grpcTag-full.tar.gz (tar -tzf failed); rebuilding"
    Remove-Item -Force $fullTarball
}

Write-Host "building grpc-$grpcTag-full.tar.gz"
$work = Join-Path ([System.IO.Path]::GetTempPath()) ([System.Guid]::NewGuid().ToString())
New-Item -ItemType Directory -Force -Path $work | Out-Null
try {
    tar -xzf (Join-Path $cache "grpc-$grpcTag.tar.gz") -C $work
    # The commit-pinned archive (R26-1) extracts to grpc-<sha>, a tag archive
    # to grpc-<tag> - derive the top-level dir from the tar listing the same
    # way the DEPS loop below does, matching scripts/fetch_deps.sh.
    $grpcListing = tar -tzf (Join-Path $cache "grpc-$grpcTag.tar.gz")
    $grpcDir = Join-Path $work ($grpcListing | Select-Object -First 1).Split("/")[0]
    foreach ($dep in $deps) {
        tar -xzf (Join-Path $cache $dep.name) -C $work
        $listing = tar -tzf (Join-Path $cache $dep.name)
        $srcDir = ($listing | Select-Object -First 1).Split("/")[0]
        $targetPath = Join-Path $grpcDir ("third_party/" + $dep.target)
        $targetParent = Split-Path -Parent $targetPath
        New-Item -ItemType Directory -Force -Path $targetParent | Out-Null
        if (Test-Path $targetPath) {
            Remove-Item -Recurse -Force $targetPath
        }
        Move-Item (Join-Path $work $srcDir) $targetPath
    }
    tar -czf $fullTarball -C $work (Split-Path -Leaf $grpcDir)
    Write-Host "wrote $fullTarball"
}
finally {
    Remove-Item -Recurse -Force $work -ErrorAction SilentlyContinue
}
