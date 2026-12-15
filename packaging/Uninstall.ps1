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
Write-Host "Uninstalling OpenFrameGen from $InstallDir..."

foreach ($p in @("OpenFrameGen", "open-framegen", "ofg-bench")) {
    Get-Process -Name $p | Stop-Process -Force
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
    # Defer directory deletion if Uninstall.ps1 itself is inside $InstallDir
    $EscDir = $InstallDir.Replace("'", "''")
    $Cmd = "Start-Sleep -Milliseconds 700; Remove-Item -LiteralPath '$EscDir' -Recurse -Force -ErrorAction SilentlyContinue"
    Start-Process -FilePath "powershell.exe" -ArgumentList @("-NoProfile", "-WindowStyle", "Hidden", "-Command", $Cmd)
}

Write-Host "OpenFrameGen uninstalled."
