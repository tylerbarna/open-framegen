[CmdletBinding()]
param(
    [string]$InstallDir = "",
    [switch]$RemoveSettings
)

$ErrorActionPreference = "SilentlyContinue"
if (-not $InstallDir) {
    if (Test-Path (Join-Path $PSScriptRoot "OpenFrameGen.exe")) {
        $InstallDir = $PSScriptRoot
    } else {
        $InstallDir = Join-Path $env:LOCALAPPDATA "Programs\OpenFrameGen"
    }
}
$InstallDir = [System.IO.Path]::GetFullPath($InstallDir)
if ($InstallDir.Length -gt 3) {
    $InstallDir = $InstallDir.TrimEnd('\')
}
Write-Host "Uninstalling OpenFrameGen from $InstallDir..."

foreach ($p in @("OpenFrameGen", "open-framegen", "ofg-bench")) {
    Get-Process -Name $p -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
}
Start-Sleep -Milliseconds 300

$ShortcutPath = Join-Path $env:APPDATA "Microsoft\Windows\Start Menu\Programs\OpenFrameGen.lnk"
if (Test-Path $ShortcutPath) {
    Remove-Item -Path $ShortcutPath -Force
}

$EnvKey = [Microsoft.Win32.Registry]::CurrentUser.OpenSubKey("Environment", $true)
if ($EnvKey) {
    try {
        $UserPath = $EnvKey.GetValue("Path", $null, [Microsoft.Win32.RegistryValueOptions]::DoNotExpandEnvironmentNames)
        if ($UserPath) {
            $NormInstall = $InstallDir.TrimEnd('\')
            $Parts = @($UserPath.Split(";") | Where-Object { $_ -and ($_.Trim() -ne "") })
            $Filtered = @($Parts | Where-Object { $_.Trim().TrimEnd('\') -ine $NormInstall })
            if ($Filtered.Count -ne $Parts.Count) {
                $NewPath = $Filtered -join ";"
                if ($NewPath) {
                    $Kind = try { $EnvKey.GetValueKind("Path") } catch { [Microsoft.Win32.RegistryValueKind]::ExpandString }
                    $EnvKey.SetValue("Path", $NewPath, $Kind)
                } else {
                    $EnvKey.DeleteValue("Path", $false)
                }
                try {
                    if (-not ("OfgNativeMethods" -as [type])) {
                        Add-Type -TypeDefinition @"
using System;
using System.Runtime.InteropServices;
public static class OfgNativeMethods {
    [DllImport("user32.dll", SetLastError = true, CharSet = CharSet.Auto)]
    public static extern IntPtr SendMessageTimeout(
        IntPtr hWnd, uint Msg, UIntPtr wParam, string lParam,
        uint fuFlags, uint uTimeout, out UIntPtr lpdwResult);
}
"@
                    }
                    $result = [UIntPtr]::Zero
                    [void][OfgNativeMethods]::SendMessageTimeout([IntPtr]0xffff, 0x001A, [UIntPtr]::Zero, "Environment", 0x0002, 1000, [ref]$result)
                } catch {
                }
            }
        }
    } finally {
        $EnvKey.Close()
    }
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
    Get-ChildItem -LiteralPath $InstallDir -Force -ErrorAction SilentlyContinue | Where-Object { $_.Name -ine "Uninstall.ps1" } | Remove-Item -Recurse -Force -ErrorAction SilentlyContinue
    # Defer directory deletion from $env:TEMP using cmd.exe so the child process starts fast and holds no CWD lock
    Start-Process -FilePath "cmd.exe" -WorkingDirectory $env:TEMP -WindowStyle Hidden -ArgumentList @("/d", "/c", "ping -n 2 127.0.0.1 >nul & rmdir /s /q `"$InstallDir`"")
}

Write-Host "OpenFrameGen uninstalled."
