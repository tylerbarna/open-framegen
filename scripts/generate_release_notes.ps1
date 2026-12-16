[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [string]$TagName,
    [string]$TargetRef = "HEAD",
    [string]$PreviousTag = "",
    [string]$DistDir = "",
    [string]$OutFile = ""
)

$ErrorActionPreference = "Stop"
$RepoRoot = Split-Path -Parent $PSScriptRoot

function Invoke-Git {
    param([string[]]$GitArgs)
    $prev = $ErrorActionPreference
    $ErrorActionPreference = "Continue"
    try {
        return @(& git -c safe.directory=* @GitArgs 2>$null)
    } finally {
        $ErrorActionPreference = $prev
    }
}

Push-Location $RepoRoot
try {
    $ResolvedTarget = $TargetRef
    if ($TargetRef -eq "HEAD") {
        $tagExists = (Invoke-Git @("tag", "-l", $TagName)) -join ""
        if ($tagExists) {
            $ResolvedTarget = $TagName
        }
    }

    if (-not $PreviousTag) {
        $allTags = Invoke-Git @("tag", "-l", "v*", "--sort=-v:refname")
        foreach ($t in $allTags) {
            if ($t -and ($t -ne $TagName)) {
                # Ensure tag is an ancestor of ResolvedTarget
                $null = Invoke-Git @("merge-base", "--is-ancestor", $t, $ResolvedTarget)
                if ($LASTEXITCODE -eq 0) {
                    $PreviousTag = $t
                    break
                }
            }
        }
    }

    $Range = if ($PreviousTag) { "$PreviousTag..$ResolvedTarget" } else { $ResolvedTarget }
    $Sep = [char]0x1F
    $RawCommits = Invoke-Git @("log", $Range, "--no-merges", "--pretty=format:%H$Sep%s$Sep%an")

    $Features = @()
    $Fixes = @()
    $Profiles = @()
    $PackagingCi = @()
    $Docs = @()
    $Contributors = [System.Collections.Generic.HashSet[string]]::new([System.StringComparer]::OrdinalIgnoreCase)

    foreach ($line in $RawCommits) {
        if (-not $line) { continue }
        $parts = $line.Split($Sep)
        if ($parts.Count -lt 3) { continue }
        $sha = $parts[0]
        $shortSha = $sha.Substring(0, [Math]::Min(7, $sha.Length))
        $subj = $parts[1].Trim()
        $author = $parts[2].Trim()
        if ($author) {
            [void]$Contributors.Add($author)
        }

        $changedFiles = @(Invoke-Git @("diff-tree", "--root", "--no-commit-id", "--name-only", "-r", $sha) | Where-Object { $_ })
        $onlyProfiles = $changedFiles.Count -gt 0 -and (@($changedFiles | Where-Object { $_ -notlike "profiles/community/*" }).Count -eq 0)
        $onlyDocs = $changedFiles.Count -gt 0 -and (@($changedFiles | Where-Object { $_ -notmatch '(\.md$|^docs/)' }).Count -eq 0)
        $onlyInfra = $changedFiles.Count -gt 0 -and (@($changedFiles | Where-Object { $_ -notmatch '^(\.github/|packaging/|scripts/|CMakeLists\.txt$)' }).Count -eq 0)
        $isReleaseBump = ($subj -match '^(Prepare release|Bump )\b') -and ($changedFiles.Count -gt 0) -and (@($changedFiles | Where-Object { $_ -notmatch '^(CMakeLists\.txt|CHANGELOG\.md)$' }).Count -eq 0)

        $entry = "- $subj ($shortSha)"
        if ($onlyProfiles) {
            $Profiles += $entry
        } elseif ($onlyDocs) {
            $Docs += $entry
        } elseif ($onlyInfra -or $isReleaseBump) {
            $PackagingCi += $entry
        } elseif ($subj -match '^(Fix|Harden|Guard|Prevent|Resolve|Repair|Correct|Avoid)\b') {
            $Fixes += $entry
        } else {
            $Features += $entry
        }
    }

    $lines = @()
    $lines += "## OpenFrameGen $TagName"
    $lines += ""
    if ($PreviousTag) {
        $lines += "Changes since **$PreviousTag**:"
    } else {
        $lines += "Changes in ${TagName}:"
    }
    $lines += ""

    if ($Features.Count -gt 0) {
        $lines += "### Features & Enhancements"
        $lines += $Features
        $lines += ""
    }
    if ($Fixes.Count -gt 0) {
        $lines += "### Bug Fixes & Reliability"
        $lines += $Fixes
        $lines += ""
    }
    if ($Profiles.Count -gt 0) {
        $lines += "### Community Profiles"
        $lines += $Profiles
        $lines += ""
    }
    if ($PackagingCi.Count -gt 0) {
        $lines += "### Packaging & CI"
        $lines += $PackagingCi
        $lines += ""
    }
    if ($Docs.Count -gt 0) {
        $lines += "### Documentation"
        $lines += $Docs
        $lines += ""
    }

    $lines += "### Platform & Hardware Testing Status"
    $lines += "- **Windows:** Tested on **NVIDIA GeForce RTX 2080** (D3D11 + NVOF/HLSL), **NVIDIA GeForce RTX 3050 Ti Laptop GPU + Intel Iris Xe Graphics** (hybrid Optimus, NVOF/HLSL, Windows 11), and **AMD Ryzen Z1 Extreme / Radeon 780M** (1920x1080 @ 120 Hz FreeSync, HLSL compute, Windows 11), plus Microsoft WARP in CI. Other Windows GPUs use the HLSL compute path and remain untested on physical hardware."
    $lines += "- **macOS:** Tested on **Apple M1 Pro** with Metal Compute, ScreenCaptureKit, and Cocoa GUI."
    $lines += "- **Linux:** Tested with **Vulkan 1.2 Compute** via **Mesa Lavapipe** and **X11/XWayland** capture/overlay; physical Linux GPUs (NVIDIA proprietary, AMD RADV, Intel ANV) have not been tested yet."
    $lines += ""

    if ($Contributors.Count -gt 0) {
        $sortedContrib = @($Contributors | Sort-Object)
        $lines += "### Contributors"
        $lines += ($sortedContrib -join ", ")
        $lines += ""
    }

    if ($DistDir -and (Test-Path $DistDir)) {
        $shaFiles = Get-ChildItem -Path $DistDir -Filter "*-SHA256.txt" -File | Sort-Object Name
        if ($shaFiles.Count -gt 0) {
            $lines += "### SHA-256 Checksums"
            $lines += '```text'
            foreach ($sf in $shaFiles) {
                $lines += (Get-Content -Path $sf.FullName -Raw).Trim()
            }
            $lines += '```'
            $lines += ""
        }
    }

    $outText = ($lines -join "`n").TrimEnd() + "`n"
    if ($OutFile) {
        $parent = Split-Path -Parent $OutFile
        if ($parent -and -not (Test-Path $parent)) {
            New-Item -ItemType Directory -Force -Path $parent | Out-Null
        }
        Set-Content -Path $OutFile -Value $outText -Encoding UTF8
    } else {
        Write-Output $outText
    }
} finally {
    Pop-Location
}
