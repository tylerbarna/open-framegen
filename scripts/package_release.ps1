[CmdletBinding()]
param(
    [string]$BuildDir = (Join-Path $env:TEMP "open-framegen-build"),
    [string]$OutDir = ""
)

$ErrorActionPreference = "Stop"
$RepoRoot = Split-Path -Parent $PSScriptRoot
if (-not $OutDir) {
    $OutDir = Join-Path $RepoRoot "dist"
}

$CMakeTxt = Get-Content (Join-Path $RepoRoot "CMakeLists.txt") -Raw
if ($CMakeTxt -match 'project\(open_framegen VERSION ([0-9]+\.[0-9]+\.[0-9]+)') {
    $Version = $Matches[1]
} else {
    throw "Unable to parse version from CMakeLists.txt"
}

$PkgName = "open-framegen-v$Version-win64"
$StageDir = Join-Path $OutDir "stage"
$ZipPath = Join-Path $OutDir "$PkgName.zip"
$ShaPath = Join-Path $OutDir "$PkgName-SHA256.txt"

Write-Host "Packaging OpenFrameGen v$Version..."
if (-not (Test-Path (Join-Path $BuildDir "OpenFrameGen.exe"))) {
    throw "Missing $BuildDir\OpenFrameGen.exe. Build Release targets with CMake first."
}

if (Test-Path $StageDir) { Remove-Item $StageDir -Recurse -Force }
New-Item -ItemType Directory -Force -Path (Join-Path $StageDir "shaders\neural") | Out-Null
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null

foreach ($bin in @("OpenFrameGen.exe", "open-framegen.exe", "ofg-bench.exe")) {
    Copy-Item (Join-Path $BuildDir $bin) (Join-Path $StageDir $bin) -Force
}
Copy-Item (Join-Path $BuildDir "shaders\*.cso") (Join-Path $StageDir "shaders") -Force
Copy-Item (Join-Path $BuildDir "shaders\*.hlsl") (Join-Path $StageDir "shaders") -Force
Copy-Item (Join-Path $BuildDir "shaders\*.hlsli") (Join-Path $StageDir "shaders") -Force
Copy-Item (Join-Path $BuildDir "shaders\neural\*.cso") (Join-Path $StageDir "shaders\neural") -Force
$CommunityProfiles = Join-Path $RepoRoot "profiles\community"
if (Test-Path $CommunityProfiles) {
    $StageProfDir = Join-Path $StageDir "profiles\community"
    New-Item -ItemType Directory -Force -Path $StageProfDir | Out-Null
    Copy-Item (Join-Path $CommunityProfiles "*.json") $StageProfDir -Force
}
$DocsDir = Join-Path $RepoRoot "docs"
if (Test-Path $DocsDir) {
    $StageDocsDir = Join-Path $StageDir "docs"
    New-Item -ItemType Directory -Force -Path $StageDocsDir | Out-Null
    Copy-Item (Join-Path $DocsDir "*.md") $StageDocsDir -Force
}
Copy-Item (Join-Path $RepoRoot "README.md") (Join-Path $StageDir "README.md") -Force
Copy-Item (Join-Path $RepoRoot "LICENSE") (Join-Path $StageDir "LICENSE") -Force
if (Test-Path (Join-Path $RepoRoot "CHANGELOG.md")) {
    Copy-Item (Join-Path $RepoRoot "CHANGELOG.md") (Join-Path $StageDir "CHANGELOG.md") -Force
}
Copy-Item (Join-Path $RepoRoot "packaging\Install.ps1") (Join-Path $StageDir "Install.ps1") -Force
Copy-Item (Join-Path $RepoRoot "packaging\Uninstall.ps1") (Join-Path $StageDir "Uninstall.ps1") -Force

if (Test-Path $ZipPath) { Remove-Item $ZipPath -Force }
Compress-Archive -Path (Join-Path $StageDir "*") -DestinationPath $ZipPath -CompressionLevel Optimal

$Iscc = Get-Command "iscc.exe" -ErrorAction SilentlyContinue
if (-not $Iscc) {
    foreach ($cand in @(
        "${env:ProgramFiles(x86)}\Inno Setup 6\ISCC.exe",
        "$env:ProgramFiles\Inno Setup 6\ISCC.exe"
    )) {
        if (Test-Path $cand) { $Iscc = $cand; break }
    }
} else {
    $Iscc = $Iscc.Source
}

if ($Iscc) {
    & $Iscc "/DMyAppVersion=$Version" "/DStageDir=$StageDir" "/DOutputDir=$OutDir" (Join-Path $RepoRoot "packaging\OpenFrameGen.iss")
    if ($LASTEXITCODE -ne 0) {
        throw "Inno Setup compiler ($Iscc) failed with exit code $LASTEXITCODE"
    }
}

$Lines = @()
$ZipHash = (Get-FileHash -Path $ZipPath -Algorithm SHA256).Hash.ToLowerInvariant()
$Lines += "$ZipHash  $(Split-Path -Leaf $ZipPath)"

$SetupExe = Join-Path $OutDir "OpenFrameGen-v$Version-win64-Setup.exe"
if (Test-Path $SetupExe) {
    $SetupHash = (Get-FileHash -Path $SetupExe -Algorithm SHA256).Hash.ToLowerInvariant()
    $Lines += "$SetupHash  $(Split-Path -Leaf $SetupExe)"
}
[System.IO.File]::WriteAllText($ShaPath, (($Lines -join "`n") + "`n"), [System.Text.Encoding]::ASCII)

Remove-Item $StageDir -Recurse -Force
Write-Host "Release artifacts written to $OutDir"
Get-Content $ShaPath
