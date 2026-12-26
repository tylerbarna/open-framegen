[CmdletBinding()]
param(
    [string]$InstallDir = "",
    [switch]$RemoveSettings
)

$ErrorActionPreference = "Stop"

function Resolve-SafeInstallDir([string]$RawDir) {
    if ([string]::IsNullOrWhiteSpace($RawDir)) {
        throw "Refusing to uninstall: InstallDir is empty."
    }
    $full = [System.IO.Path]::GetFullPath($RawDir)
    if ($full.StartsWith("\\")) {
        throw "Refusing to uninstall from UNC path '$full'."
    }
    $root = [System.IO.Path]::GetPathRoot($full)
    $norm = $full.TrimEnd('\')
    if ($full.Length -le 3 -or [string]::IsNullOrWhiteSpace($norm) -or ($root -and $norm -ieq $root.TrimEnd('\'))) {
        throw "Refusing to uninstall from drive root '$full'."
    }

    $ProtectedEnvDirs = @(
        $env:USERPROFILE,
        $env:LOCALAPPDATA,
        $env:APPDATA,
        $env:SystemRoot,
        $env:WINDIR,
        $env:ProgramFiles,
        ${env:ProgramFiles(x86)},
        $env:ProgramData,
        $env:TEMP,
        $env:TMP
    )
    foreach ($p in $ProtectedEnvDirs) {
        if (-not [string]::IsNullOrWhiteSpace($p)) {
            $normProtected = [System.IO.Path]::GetFullPath($p).TrimEnd('\')
            if ($norm -ieq $normProtected) {
                throw "Refusing to uninstall from protected system or user directory '$norm'."
            }
        }
    }
    if (-not [string]::IsNullOrWhiteSpace($env:LOCALAPPDATA)) {
        $programsDir = [System.IO.Path]::GetFullPath((Join-Path $env:LOCALAPPDATA "Programs")).TrimEnd('\')
        if ($norm -ieq $programsDir) {
            throw "Refusing to uninstall from protected directory '$norm'."
        }
    }

    return $norm
}

if (-not $InstallDir) {
    if (Test-Path -LiteralPath (Join-Path $PSScriptRoot "OpenFrameGen.exe") -PathType Leaf) {
        $InstallDir = $PSScriptRoot
    } else {
        $InstallDir = Join-Path $env:LOCALAPPDATA "Programs\OpenFrameGen"
    }
}
$InstallDir = Resolve-SafeInstallDir $InstallDir

$HasExeMarker = Test-Path -LiteralPath (Join-Path $InstallDir "OpenFrameGen.exe") -PathType Leaf
$HasUninstallMarker = Test-Path -LiteralPath (Join-Path $InstallDir "Uninstall.ps1") -PathType Leaf
if (-not ($HasExeMarker -or $HasUninstallMarker)) {
    throw "Refusing to uninstall from '$InstallDir': expected OpenFrameGen.exe or Uninstall.ps1 marker was not found."
}

$ErrorActionPreference = "SilentlyContinue"
Write-Host "Uninstalling OpenFrameGen from $InstallDir..."

foreach ($p in @("OpenFrameGen", "open-framegen", "ofg-bench")) {
    Get-Process -Name $p -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
}
Start-Sleep -Milliseconds 300

$ShortcutPath = Join-Path $env:APPDATA "Microsoft\Windows\Start Menu\Programs\OpenFrameGen.lnk"
if (Test-Path -LiteralPath $ShortcutPath) {
    Remove-Item -LiteralPath $ShortcutPath -Force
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
if (Test-Path -LiteralPath $UninstallKey) {
    Remove-Item -LiteralPath $UninstallKey -Recurse -Force
}

if ($RemoveSettings) {
    $SettingsDir = Join-Path $env:APPDATA "OpenFrameGen"
    if (Test-Path -LiteralPath $SettingsDir) {
        Remove-Item -LiteralPath $SettingsDir -Recurse -Force
    }
}

# Delete only what OpenFrameGen ships. The folder may be shared: the ZIP has no top-level folder, so it is
# easily extracted straight into Downloads, and -InstallDir can point anywhere.
$OwnFiles = @(
    "OpenFrameGen.exe", "open-framegen.exe", "ofg-bench.exe",
    "README.md", "LICENSE", "CHANGELOG.md", "Install.ps1", "Uninstall.ps1",
    "shaders\*.cso", "shaders\*.hlsl", "shaders\*.hlsli", "shaders\neural\*.cso",
    "profiles\community\*.json",
    "docs\ARCHITECTURE.md", "docs\HANDHELDS.md", "docs\LINUX_ROADMAP.md"
)
foreach ($rel in $OwnFiles) {
    $dir = Join-Path $InstallDir (Split-Path -Parent $rel)
    if (Test-Path -LiteralPath $dir -PathType Container) {
        Get-ChildItem -LiteralPath $dir -Filter (Split-Path -Leaf $rel) -File -Force |
            ForEach-Object { Remove-Item -LiteralPath $_.FullName -Force }
    }
}
foreach ($sub in @("shaders\neural", "shaders", "profiles\community", "profiles", "docs")) {
    $dir = Join-Path $InstallDir $sub
    if ((Test-Path -LiteralPath $dir -PathType Container) -and -not (Get-ChildItem -LiteralPath $dir -Force)) {
        Remove-Item -LiteralPath $dir -Force
    }
}

if (Get-ChildItem -LiteralPath $InstallDir -Force) {
    Write-Host "Kept '$InstallDir': it contains files that are not part of OpenFrameGen."
} else {
    # The folder can still be this process's working directory, so remove it shortly after we exit.
    # rmdir without /s only ever removes an empty folder.
    $CmdExe = Join-Path $env:SystemRoot "System32\cmd.exe"
    $PrevUninstallDir = $env:OFG_UNINSTALL_DIR
    $env:OFG_UNINSTALL_DIR = $InstallDir
    try {
        Start-Process -FilePath $CmdExe -WorkingDirectory $env:TEMP -WindowStyle Hidden -ArgumentList @("/d", "/c", 'ping -n 2 127.0.0.1 >nul & rmdir "%OFG_UNINSTALL_DIR%"')
    } finally {
        if ($null -eq $PrevUninstallDir) {
            Remove-Item Env:OFG_UNINSTALL_DIR -ErrorAction SilentlyContinue
        } else {
            $env:OFG_UNINSTALL_DIR = $PrevUninstallDir
        }
    }
}

Write-Host "OpenFrameGen uninstalled."
