[CmdletBinding()]
param(
    [string]$ProfilesDir = ""
)

$ErrorActionPreference = "Stop"
$RepoRoot = Split-Path -Parent $PSScriptRoot
if (-not $ProfilesDir) {
    $ProfilesDir = Join-Path $RepoRoot "profiles\community"
}

if (-not (Test-Path $ProfilesDir)) {
    throw "Community profiles directory not found: $ProfilesDir"
}

$Files = Get-ChildItem -Path $ProfilesDir -Filter "*.json" -File | Sort-Object Name
if ($Files.Count -eq 0) {
    throw "No JSON profile files found in $ProfilesDir"
}

$SeenNames = @{}
$SeenExes = @{}
$Errors = @()

foreach ($f in $Files) {
    if ($f.Name -cnotmatch '^[a-z0-9_.-]+\.json$') {
        $Errors += "$($f.Name): filename must be lowercase kebab-case (a-z, 0-9, '.', '_', '-')"
    }

    try {
        $obj = Get-Content -Path $f.FullName -Raw -Encoding UTF8 | ConvertFrom-Json
    } catch {
        $Errors += "$($f.Name): invalid JSON ($($_.Exception.Message))"
        continue
    }

    if ($obj.schema_version -ne 1) {
        $Errors += "$($f.Name): schema_version must be 1"
    }
    if (-not $obj.name -or [string]::IsNullOrWhiteSpace([string]$obj.name)) {
        $Errors += "$($f.Name): 'name' is required"
    }

    $hasFilter = ($obj.window_filter -and -not [string]::IsNullOrWhiteSpace([string]$obj.window_filter))
    $hasExe = ($obj.exe_name -and -not [string]::IsNullOrWhiteSpace([string]$obj.exe_name))
    if (-not $hasFilter -and -not $hasExe) {
        $Errors += "$($f.Name): at least one of 'window_filter' or 'exe_name' must be non-empty"
    }

    $fps = [string]$obj.target_fps_mode
    $fpsValid = $false
    if ($fps -ieq "auto") {
        $fpsValid = $true
    } elseif ($fps -match '^([0-9]+(\.[0-9]+)?)x$') {
        $m = [double]$Matches[1]
        $fpsValid = ($m -ge 1.1 -and $m -le 8.0)
    } elseif ($fps -match '^[0-9]+(\.[0-9]+)?$') {
        $hz = [double]$fps
        $fpsValid = ($hz -ge 24.0 -and $hz -le 500.0)
    }
    if (-not $fpsValid) {
        $Errors += "$($f.Name): invalid target_fps_mode '$fps'"
    }

    if (@("auto", "nvof", "hlsl") -notcontains ([string]$obj.backend).ToLowerInvariant()) {
        $Errors += "$($f.Name): invalid backend '$($obj.backend)'"
    }
    if (@("auto", "quality", "balanced", "performance") -notcontains ([string]$obj.quality).ToLowerInvariant()) {
        $Errors += "$($f.Name): invalid quality '$($obj.quality)'"
    }
    if (@("standard", "strong", "off", "custom") -notcontains ([string]$obj.hud_strength).ToLowerInvariant()) {
        $Errors += "$($f.Name): invalid hud_strength '$($obj.hud_strength)'"
    }

    if ($null -eq $obj.vrr_clamp -or $obj.vrr_clamp -isnot [bool]) {
        $Errors += "$($f.Name): vrr_clamp must be a boolean"
    }
    if ($null -eq $obj.allow_tearing -or $obj.allow_tearing -isnot [bool]) {
        $Errors += "$($f.Name): allow_tearing must be a boolean"
    }

    $ranges = @{
        cut_mad_thresh  = @(0.05, 0.80)
        cut_hist_thresh = @(0.10, 0.99)
        occ_thresh      = @(0.25, 12.0)
        hud_diff_thresh = @(0.00, 0.25)
        hud_edge_thresh = @(0.01, 999.0)
    }
    foreach ($k in $ranges.Keys) {
        if ($null -ne $obj.$k) {
            try {
                $val = [double]$obj.$k
                $lo = $ranges[$k][0]
                $hi = $ranges[$k][1]
                if ($val -lt $lo -or $val -gt $hi) {
                    $Errors += "$($f.Name): $k=$val outside [$lo, $hi]"
                }
            } catch {
                $Errors += "$($f.Name): $k must be numeric"
            }
        }
    }

    if (-not $obj.tested_hardware -or $obj.tested_hardware.Count -lt 1) {
        $Errors += "$($f.Name): tested_hardware must contain at least one tested GPU entry"
    } else {
        foreach ($hw in $obj.tested_hardware) {
            $gpuStr = [string]$hw.gpu
            $resStr = [string]$hw.resolution
            if (-not $hw.gpu -or [string]::IsNullOrWhiteSpace($gpuStr)) {
                $Errors += "$($f.Name): tested_hardware entry missing 'gpu'"
            } elseif (-not $f.Name.StartsWith("_") -and $gpuStr -match 'Your GPU|<.*>') {
                $Errors += "$($f.Name): replace placeholder tested_hardware.gpu with your actual GPU model"
            }
            if (-not $hw.resolution -or [string]::IsNullOrWhiteSpace($resStr)) {
                $Errors += "$($f.Name): tested_hardware entry missing 'resolution'"
            } elseif (-not $f.Name.StartsWith("_") -and $resStr -match 'Your Resolution|e\.g\.|<.*>') {
                $Errors += "$($f.Name): replace placeholder tested_hardware.resolution with your tested resolution (e.g. 1920x1080)"
            }
            if (-not $f.Name.StartsWith("_")) {
                if ($null -eq $hw.source_fps) {
                    $Errors += "$($f.Name): tested_hardware entry missing 'source_fps'"
                } else {
                    try {
                        $srcFps = [double]$hw.source_fps
                        if ($srcFps -le 0) {
                            $Errors += "$($f.Name): tested_hardware.source_fps must be > 0 (replace placeholder with tested baseline FPS)"
                        }
                    } catch {
                        $Errors += "$($f.Name): tested_hardware.source_fps must be numeric"
                    }
                }
            }
        }
    }

    if (-not $f.Name.StartsWith("_")) {
        $nameKey = ([string]$obj.name).Trim().ToLowerInvariant()
        if ($SeenNames.ContainsKey($nameKey)) {
            $Errors += "$($f.Name): duplicate profile name '$($obj.name)' (also in $($SeenNames[$nameKey]))"
        } else {
            $SeenNames[$nameKey] = $f.Name
        }

        if ($hasExe) {
            $exeKey = ([string]$obj.exe_name).Trim().ToLowerInvariant()
            if ($SeenExes.ContainsKey($exeKey)) {
                $Errors += "$($f.Name): duplicate exe_name '$($obj.exe_name)' (also in $($SeenExes[$exeKey]))"
            } else {
                $SeenExes[$exeKey] = $f.Name
            }
        }
    }
}

if ($Errors.Count -gt 0) {
    Write-Error ("Profile validation failed:`n - " + ($Errors -join "`n - "))
    exit 1
}

Write-Host "Validated $($Files.Count) community profile file(s) successfully."
