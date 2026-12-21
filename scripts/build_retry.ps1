# Retry-wrapped build for LocalWisperFlow.
# Phase 1: builds llama_ext + all targets.
# Phase 2: re-runs cmake configure so the full static-link closure from
# build/llama-install is picked up.
#
# usage: powershell -ExecutionPolicy Bypass -File scripts\build_retry.ps1

$Root = Split-Path -Parent $PSScriptRoot
# R27-6: every path derives from the repo root ($PSScriptRoot/..) - the
# previous version hardcoded C:/Users/devan/... developer-machine paths.
# cmake -D values use forward slashes (same convention as the ci.yml
# windows leg, which does $env:GITHUB_WORKSPACE -replace '\\','/').
$RootFwd = $Root -replace '\\','/'
$Build = Join-Path $Root 'build'
$Attempts = 30
$DelayBase = 10   # seconds, grows per attempt (max 120)

function Run-WithRetry {
    param([string]$Label, [string[]]$Cmd)
    $CmdStr = $Cmd -join ' '
    for ($i = 1; $i -le $Attempts; $i++) {
        $delay = [Math]::Min(120, $DelayBase * $i)
        Write-Host "[$Label] attempt $i/$Attempts: $CmdStr"
        try {
            & $Cmd 2>&1
            $rc = $LASTEXITCODE
        } catch {
            Write-Host "[$Label] exception: $_"
            $rc = 1
        }
        if ($rc -eq 0) {
            Write-Host "[$Label] OK"
            return $true
        }
        Write-Host "[$Label] FAILED exit=$rc — retrying in ${delay}s ..."
        Start-Sleep -Seconds $delay
    }
    Write-Host "[$Label] FAILED after $Attempts attempts"
    return $false
}

# ---------- Phase 1 build ----------
$cmake = Get-Command cmake -ErrorAction SilentlyContinue
if ($null -eq $cmake) { $cmake = 'cmake' } else { $cmake = $cmake.Source }

$ok = Run-WithRetry -Label "phase1-build" -Cmd @(
    $cmake, '--build', $Build, '--config', 'Release', '--parallel', '4'
)
if (-not $ok) { Write-Host 'BUILD PHASE 1 FAILED'; exit 1 }

# ---------- Phase 2 re-configure ----------
$ok = Run-WithRetry -Label "phase2-reconfigure" -Cmd @(
    $cmake, '-S', $Root, '-B', $Build,
    '-G', 'MinGW Makefiles',
    '-DCMAKE_BUILD_TYPE=Release',
    '-DCMAKE_CXX_COMPILER=g++', '-DCMAKE_C_COMPILER=gcc',
    "-DLLAMA_URL=file://$RootFwd/_deps-cache/llama-b10603.tar.gz",
    # W10-13 (post-fix review 2026-12-21): the old '-DLWF_BUILD_GRPC=OFF'
    # line is REMOVED - that option has not existed in CMakeLists.txt since
    # LWF_BUILD_FULL subsumed it, so an unknown -D was silently cached and
    # ignored while the "offline" reconfigure still cloned grpc from the
    # network via its default GIT_TAG path. The retry now carries the same
    # GRPC_URL=file:// override both CI windows legs use, so grpc also comes
    # from the local cache. Requires scripts/fetch_deps.ps1 to have run once
    # (it builds _deps-cache/grpc-v1.71.0-full.tar.gz).
    "-DGRPC_URL=file://$RootFwd/_deps-cache/grpc-v1.71.0-full.tar.gz",
    '-DLLAMA_JOBS=4',
    "-DFETCHCONTENT_SOURCE_DIR_MINIAUDIO=$RootFwd/_deps-src/miniaudio",
    "-DFETCHCONTENT_SOURCE_DIR_WHISPER=$RootFwd/_deps-src/whisper",
    "-DFETCHCONTENT_SOURCE_DIR_JSON=$RootFwd/_deps-src/json",
    "-DFETCHCONTENT_SOURCE_DIR_DOCTEST=$RootFwd/_deps-src/doctest",
    "-DFETCHCONTENT_SOURCE_DIR_GLFW=$RootFwd/_deps-src/glfw",
    "-DFETCHCONTENT_SOURCE_DIR_IMGUI=$RootFwd/_deps-src/imgui",
    "-DONNXRUNTIME_DIR=$RootFwd/third_party/onnxruntime"
)
if (-not $ok) { Write-Host 'BUILD PHASE 2 RECONFIGURE FAILED'; exit 1 }

# ---------- Phase 2 build ----------
$ok = Run-WithRetry -Label "phase2-build" -Cmd @(
    $cmake, '--build', $Build, '--config', 'Release', '--parallel', '4'
)
if (-not $ok) { Write-Host 'BUILD PHASE 2 FAILED'; exit 1 }

Write-Host 'ALL BUILD PHASES COMPLETE'
