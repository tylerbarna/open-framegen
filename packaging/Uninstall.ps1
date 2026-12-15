[CmdletBinding()]
param(
    [string]$InstallDir = (Join-Path $env:LOCALAPPDATA "Programs\OpenFrameGen"),
    [switch]$RemoveSettings
)

$ErrorActionPreference = "SilentlyContinue"
Write-Host "Uninstalling OpenFrameGen from $InstallDir..."

foreach ($p in @("OpenFrameGen", "open-framegen", "ofg-bench")) {
    Get-Process -Name $p | Stop-Process -Force
}
Start-Sleep -Milliseconds 300

$ShortcutPath = Join-Path $env:APPDATA "Microsoft\Windows\Start Menu\Programs\OpenFrameGen.lnk"
if (Test-Path $ShortcutPath) {
    Remove-Item -Path $ShortcutPath -Force
}

$UserPath = [Environment]::GetEnvironmentVariable("Path", "User")
if ($UserPath) {
    $Filtered = $UserPath.Split(";") | Where-Object { $_ -and ($_.TrimEnd('\') -ne $InstallDir.TrimEnd('\')) }
    [Environment]::SetEnvironmentVariable("Path", ($Filtered -join ";"), "User")
}

$UninstallKey = "HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\OpenFrameGen"
if (Test-Path $UninstallKey) {
    Remove-Item -Path $UninstallKey -Recurse -Force
}

if ($RemoveSettings) {
    $SettingsDir = Join-Path $env:APPDATA "OpenFrameGen"
    if (Test-Path $SettingsDir) {
        Remove-Item -Path $SettingsDir -Recurse -Force
    }
}

if (Test-Path $InstallDir) {
    # Defer directory deletion if Uninstall.ps1 itself is inside $InstallDir
    $EscDir = $InstallDir.Replace("'", "''")
    $Cmd = "Start-Sleep -Milliseconds 700; Remove-Item -LiteralPath '$EscDir' -Recurse -Force -ErrorAction SilentlyContinue"
    Start-Process -FilePath "powershell.exe" -ArgumentList @("-NoProfile", "-WindowStyle", "Hidden", "-Command", $Cmd)
}

Write-Host "OpenFrameGen uninstalled."
