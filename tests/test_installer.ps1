# Installs from an extracted release ZIP and uninstalls again, checking that only OpenFrameGen's files go.
# Start Menu and settings are redirected to a temporary folder and PATH is left alone. The per-user
# uninstall registry entry is created and removed, so this refuses to run where OpenFrameGen is installed.
param([Parameter(Mandatory = $true)][string]$PackageDir)

$ErrorActionPreference = "Stop"
if (Test-Path "HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\OpenFrameGen") {
    throw "OpenFrameGen is installed for this user; not touching it."
}
if (Get-Process -Name "OpenFrameGen", "open-framegen", "ofg-bench" -ErrorAction SilentlyContinue) {
    throw "OpenFrameGen is running; the installer would stop it."
}

$Root = Join-Path $env:TEMP ("ofg-installer-test-" + [guid]::NewGuid().ToString("N"))
$RealAppData = $env:APPDATA
$PathBefore = [Environment]::GetEnvironmentVariable("Path", "User")
$PowerShellExe = Join-Path $env:SystemRoot "System32\WindowsPowerShell\v1.0\powershell.exe"

function Assert([bool]$Condition, [string]$What) {
    if (-not $Condition) { throw "FAIL: $What" }
    Write-Host "ok: $What"
}
function Invoke-Script([string]$File, [string[]]$Arguments) {
    & $PowerShellExe -NoProfile -ExecutionPolicy Bypass -Command "& '$File' $($Arguments -join ' '); exit [int](-not `$?)" | Out-Host
    if ($LASTEXITCODE -ne 0) { throw "FAIL: $File exited with $LASTEXITCODE" }
}

try {
    $env:APPDATA = Join-Path $Root "appdata"
    New-Item -ItemType Directory -Force -Path $env:APPDATA | Out-Null

    # 1. Own folder: install, then uninstall removes it completely.
    $Own = Join-Path $Root "own"
    Invoke-Script (Join-Path $PackageDir "Install.ps1") @("-InstallDir '$Own'", "-AddToPath:`$false")
    Assert (Test-Path (Join-Path $Own "OpenFrameGen.exe")) "installed the app"
    Assert (Test-Path (Join-Path $Own "shaders\CSFlowLevel.cso")) "installed the shaders"
    Assert (Test-Path (Join-Path $Own "shaders\neural\CSNeuralPack.cso")) "installed the shaders of the motion network"
    Assert (Test-Path (Join-Path $env:APPDATA "Microsoft\Windows\Start Menu\Programs\OpenFrameGen.lnk")) "created the shortcut"
    & (Join-Path $Own "open-framegen.exe") --version | Out-Host
    Assert ($LASTEXITCODE -eq 0) "installed CLI runs"
    Invoke-Script (Join-Path $Own "Uninstall.ps1") @("-InstallDir '$Own'")
    for ($i = 0; $i -lt 20 -and (Test-Path $Own); $i++) { Start-Sleep -Milliseconds 250 }
    $Stray = if (Test-Path $Own) { (Get-ChildItem -LiteralPath $Own -Recurse -Force | ForEach-Object { $_.FullName.Substring($Own.Length + 1) }) -join ", " }
    Assert (-not (Test-Path $Own)) "removed its own folder (left: $Stray)"
    Assert (-not (Test-Path (Join-Path $env:APPDATA "Microsoft\Windows\Start Menu\Programs\OpenFrameGen.lnk"))) "removed the shortcut"
    Assert (-not (Test-Path "HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\OpenFrameGen")) "removed the uninstall entry"

    # 2. ZIP extracted into a folder that already has the user's files.
    $Shared = Join-Path $Root "shared [Downloads]"
    foreach ($f in @("photo.jpg", "docs\thesis.md", "shaders\mine.txt", "Projects\code.cpp")) {
        $t = Join-Path $Shared $f
        [void][IO.Directory]::CreateDirectory((Split-Path -Parent $t))
        [IO.File]::WriteAllText($t, "user data")
    }
    foreach ($src in [IO.Directory]::GetFiles($PackageDir, "*", "AllDirectories")) {
        $dst = Join-Path $Shared $src.Substring($PackageDir.TrimEnd('\').Length + 1)
        [void][IO.Directory]::CreateDirectory((Split-Path -Parent $dst))
        [IO.File]::Copy($src, $dst, $true)
    }
    Invoke-Script (Join-Path $Shared "Uninstall.ps1") @()
    Start-Sleep -Seconds 3
    $Left = @([IO.Directory]::GetFiles($Shared, "*", "AllDirectories") | ForEach-Object { $_.Substring($Shared.Length + 1) } | Sort-Object)
    Assert (($Left -join "|") -eq "docs\thesis.md|photo.jpg|Projects\code.cpp|shaders\mine.txt") "kept exactly the user's files (left: $($Left -join ', '))"

    Assert ([Environment]::GetEnvironmentVariable("Path", "User") -ceq $PathBefore) "left PATH unchanged"
    Write-Host "test_installer passed"
} finally {
    $env:APPDATA = $RealAppData
    if (Test-Path -LiteralPath $Root) { Remove-Item -LiteralPath $Root -Recurse -Force }
}
