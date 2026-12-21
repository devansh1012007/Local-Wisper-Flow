# Retries heavily for poor connections. Saves to repo root as the
# filenames that config.json expects when placed next to the binary.
# R27-5: every model that has a models.json catalog entry is sha256-verified
# BOTH after download and when already present on disk (a wrong existing
# file is deleted and re-fetched, never silently accepted). Any fetch/verify
# failure exits 1 - the script used to ignore failures and exit 0.
$Root = Split-Path -Parent $PSScriptRoot
$Attempts = 30

$CatalogPath = Join-Path $Root 'models.json'
if (-not (Test-Path $CatalogPath)) {
    Write-Host "[FAIL] models.json not found at $CatalogPath - cannot verify sha256"
    exit 1
}
$Catalog = Get-Content $CatalogPath -Raw | ConvertFrom-Json

function Get-CatalogEntry($FileName) {
    # Look up a model in models.json by file name (last path segment);
    # $null when the model is not catalogued (no pinned sha256 exists).
    $leaf = Split-Path -Leaf $FileName
    foreach ($group in @($Catalog.whisper, $Catalog.llm)) {
        foreach ($entry in @($group)) {
            if ($entry -and $entry.name -eq $leaf) { return $entry }
        }
    }
    return $null
}

function Test-FileSha256($Path, $Expected) {
    $actual = (Get-FileHash -Algorithm SHA256 $Path).Hash.ToLower()
    if ($actual -ne $Expected.ToLower()) {
        Write-Host "[FAIL] $(Split-Path -Leaf $Path): sha256 mismatch (models.json pin is the truth)"
        Write-Host "  expected $Expected"
        Write-Host "  actual   $actual"
        return $false
    }
    Write-Host "[ok] $(Split-Path -Leaf $Path): sha256 verified against models.json"
    return $true
}

function Fetch-WithRetry($Url, $FileName) {
    $Out = Join-Path $Root $FileName
    $entry = Get-CatalogEntry $FileName
    $Sha256 = $null
    if ($entry) { $Sha256 = $entry.sha256 } else {
        Write-Host "[warn] $FileName has no models.json entry - no pinned sha256 to verify"
    }
    if (Test-Path $Out) {
        # R27-5: an existing file only counts when it matches the catalog
        # hash (a partial/corrupt file used to be accepted on existence).
        if (-not $Sha256) {
            $len = (Get-Item $Out).Length
            Write-Host "[have] $FileName ($len bytes, unverified - no catalog entry)"
            return $true
        }
        if (Test-FileSha256 $Out $Sha256) {
            $len = (Get-Item $Out).Length
            Write-Host "[have] $FileName ($len bytes)"
            return $true
        }
        Write-Host "[stale] $FileName failed sha256 - discarding and re-fetching"
        Remove-Item -Force $Out
    }
    for ($i = 1; $i -le $Attempts; $i++) {
        $delay = [Math]::Min(60, 5 * $i)
        Write-Host "[try $i/$Attempts] $Url ($FileName)"
        $part = "$Out.part"
        $prevLen = 0
        if (Test-Path $part) { $prevLen = (Get-Item $part).Length }
        $eap = $ErrorActionPreference; $ErrorActionPreference = 'Continue'
        try {
            # -C - tries to resume partial .part file; -fL follows redirects
            & curl.exe -sS -L --connect-timeout 20 --max-time 3600 -C - `
                --retry 10 --retry-delay 10 --retry-all-errors -o $part $Url 2>&1 | Out-Null
        } catch { }
        $ErrorActionPreference = $eap
        if ($LASTEXITCODE -eq 0 -and (Test-Path $part)) {
            Move-Item -Force $part $Out
            if ($Sha256 -and -not (Test-FileSha256 $Out $Sha256)) {
                # R27-5: wrong bytes (upstream drift/corruption) never stay
                # on disk under the model's name.
                Remove-Item -Force $Out
                return $false
            }
            $len = (Get-Item $Out).Length
            Write-Host "[ok] $FileName ($len bytes)"
            return $true
        }
        # If we got a partial file and it grew, keep it for -C - resume next loop
        Write-Host "[retry in ${delay}s] exit=$LASTEXITCODE part=$prevLen"
        Start-Sleep -Seconds $delay
    }
    Write-Host "[FAIL] $FileName after $Attempts attempts"
    return $false
}

$Failed = @()

# User choice: base.en (~148 MB) for Whisper
# W10-11: the catalog pins the exact commit URL for this file - prefer it
# over the mutable resolve/main URL (a moved/replaced main would break this
# script's sha256 gate forever even though the pinned bytes stay fetchable;
# scripts/verify_model_hashes.sh --lint enforces the same pin rule on the
# catalog itself). Falls back to the old URL only if no catalog entry exists.
$baseEn = Get-CatalogEntry 'ggml-base.en.bin'
$baseEnUrl = if ($baseEn -and $baseEn.url) { $baseEn.url } else { 'https://huggingface.co/ggerganov/whisper.cpp/resolve/main/ggml-base.en.bin' }
if (-not (Fetch-WithRetry $baseEnUrl 'ggml-base.en.bin')) { $Failed += 'ggml-base.en.bin' }
# User choice: configured Phi-4-mini-reasoning Q8 (~4.7 GB) — may not finish quickly; we keep retrying.
# (Not in models.json, so it has no pinned sha256 - add a catalog entry to make it verifiable.)
New-Item -ItemType Directory -Force -Path (Join-Path $Root 'models/Phi-4-mini-reasoning-GGUF') | Out-Null
if (-not (Fetch-WithRetry 'https://huggingface.co/bartowski/Phi-4-mini-reasoning-GGUF/resolve/main/Phi-4-mini-reasoning-Q8_0.gguf' 'models/Phi-4-mini-reasoning-GGUF/Phi-4-mini-reasoning-Q8_0.gguf')) { $Failed += 'models/Phi-4-mini-reasoning-GGUF/Phi-4-mini-reasoning-Q8_0.gguf' }

# R27-5: propagate failures to the exit code.
if ($Failed.Count -gt 0) {
    Write-Host "FAILED model fetch/verify: $($Failed -join ', ')"
    exit 1
}
exit 0
