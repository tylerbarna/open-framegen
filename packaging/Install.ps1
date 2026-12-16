[CmdletBinding()]
param(
    [string]$InstallDir = (Join-Path $env:LOCALAPPDATA "Programs\OpenFrameGen"),
    [switch]$AddToPath = $true,
    [switch]$LaunchAfterInstall
)

$ErrorActionPreference = "Stop"
$SourceDir = $PSScriptRoot
$InstallDir = [System.IO.Path]::GetFullPath($InstallDir)
if ($InstallDir.Length -gt 3) {
    $InstallDir = $InstallDir.TrimEnd('\')
}
$SrcGuiExe = Join-Path $SourceDir "OpenFrameGen.exe"
if (-not (Test-Path -LiteralPath $SrcGuiExe -PathType Leaf)) {
    throw "Installation failed: OpenFrameGen.exe was not found in $SourceDir"
}
$Version = (Get-Item -LiteralPath $SrcGuiExe).VersionInfo.ProductVersion
if (-not $Version) {
    $Version = "0.2.3"
}

Write-Host "Installing OpenFrameGen v$Version to $InstallDir..."

$StopProcs = @("OpenFrameGen", "open-framegen", "ofg-bench")
foreach ($p in $StopProcs) {
    Get-Process -Name $p -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
}

New-Item -ItemType Directory -Force -Path $InstallDir | Out-Null
New-Item -ItemType Directory -Force -Path (Join-Path $InstallDir "shaders") | Out-Null

$CoreFiles = @("OpenFrameGen.exe", "open-framegen.exe", "ofg-bench.exe", "README.md", "LICENSE", "CHANGELOG.md", "Uninstall.ps1")
foreach ($file in $CoreFiles) {
    $src = Join-Path $SourceDir $file
    if (Test-Path -LiteralPath $src -PathType Leaf) {
        Copy-Item -LiteralPath $src -Destination (Join-Path $InstallDir $file) -Force
    }
}

$ShaderSrc = Join-Path $SourceDir "shaders"
if (Test-Path -LiteralPath $ShaderSrc -PathType Container) {
    Get-ChildItem -LiteralPath $ShaderSrc -Force | ForEach-Object {
        Copy-Item -LiteralPath $_.FullName -Destination (Join-Path $InstallDir "shaders") -Recurse -Force
    }
}

$ProfileSrc = Join-Path $SourceDir "profiles\community"
if (Test-Path -LiteralPath $ProfileSrc -PathType Container) {
    $ProfileDst = Join-Path $InstallDir "profiles\community"
    New-Item -ItemType Directory -Force -Path $ProfileDst | Out-Null
    Get-ChildItem -LiteralPath $ProfileSrc -Filter "*.json" -Force | ForEach-Object {
        Copy-Item -LiteralPath $_.FullName -Destination $ProfileDst -Force
    }
}

$DocsSrc = Join-Path $SourceDir "docs"
if (Test-Path -LiteralPath $DocsSrc -PathType Container) {
    $DocsDst = Join-Path $InstallDir "docs"
    New-Item -ItemType Directory -Force -Path $DocsDst | Out-Null
    Get-ChildItem -LiteralPath $DocsSrc -Filter "*.md" -Force | ForEach-Object {
        Copy-Item -LiteralPath $_.FullName -Destination $DocsDst -Force
    }
}

$GuiExe = Join-Path $InstallDir "OpenFrameGen.exe"
if (-not (Test-Path -LiteralPath $GuiExe -PathType Leaf)) {
    throw "Installation failed: OpenFrameGen.exe was not found in $SourceDir"
}

$StartMenuDir = Join-Path $env:APPDATA "Microsoft\Windows\Start Menu\Programs"
New-Item -ItemType Directory -Force -Path $StartMenuDir | Out-Null
$ShortcutPath = Join-Path $StartMenuDir "OpenFrameGen.lnk"
$WshShell = New-Object -ComObject WScript.Shell
$Shortcut = $WshShell.CreateShortcut($ShortcutPath)
$Shortcut.TargetPath = $GuiExe
$Shortcut.WorkingDirectory = $InstallDir
$Shortcut.IconLocation = "$GuiExe,0"
$Shortcut.Description = "OpenFrameGen - Zero-injection Direct3D 11 frame generation"
$Shortcut.Save()

function Broadcast-EnvironmentChange {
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

if ($AddToPath) {
    $EnvKey = [Microsoft.Win32.Registry]::CurrentUser.CreateSubKey("Environment")
    try {
        $UserPath = $EnvKey.GetValue("Path", "", [Microsoft.Win32.RegistryValueOptions]::DoNotExpandEnvironmentNames)
        $NormInstall = $InstallDir.TrimEnd('\')
        $RawSegments = @()
        if ($UserPath) {
            $RawSegments = @($UserPath.Split(";") | Where-Object { $_ -and ($_.Trim() -ne "") })
        }
        $AlreadyPresent = $false
        foreach ($seg in $RawSegments) {
            if ($seg.Trim().TrimEnd('\') -ieq $NormInstall) {
                $AlreadyPresent = $true
                break
            }
        }
        if (-not $AlreadyPresent) {
            $NewPath = (@($RawSegments) + $InstallDir) -join ";"
            $EnvKey.SetValue("Path", $NewPath, [Microsoft.Win32.RegistryValueKind]::ExpandString)
            Broadcast-EnvironmentChange
        }
    } finally {
        $EnvKey.Close()
    }
}

$UninstallKey = "HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\OpenFrameGen"
New-Item -Path $UninstallKey -Force | Out-Null
Set-ItemProperty -Path $UninstallKey -Name "DisplayName" -Value "OpenFrameGen"
Set-ItemProperty -Path $UninstallKey -Name "DisplayVersion" -Value $Version
Set-ItemProperty -Path $UninstallKey -Name "Publisher" -Value "OpenFrameGen Contributors"
Set-ItemProperty -Path $UninstallKey -Name "InstallLocation" -Value $InstallDir
Set-ItemProperty -Path $UninstallKey -Name "DisplayIcon" -Value "$GuiExe,0"
$PowerShellExe = Join-Path $env:SystemRoot "System32\WindowsPowerShell\v1.0\powershell.exe"
Set-ItemProperty -Path $UninstallKey -Name "UninstallString" -Value "`"$PowerShellExe`" -NoProfile -ExecutionPolicy Bypass -File `"$(Join-Path $InstallDir 'Uninstall.ps1')`" -InstallDir `"$InstallDir`""
Set-ItemProperty -Path $UninstallKey -Name "NoModify" -Value 1 -Type DWord
Set-ItemProperty -Path $UninstallKey -Name "NoRepair" -Value 1 -Type DWord

Write-Host "OpenFrameGen v$Version installed successfully."
Write-Host "  Start Menu shortcut: $ShortcutPath"
Write-Host "  CLI executable:      $(Join-Path $InstallDir 'open-framegen.exe')"

if ($LaunchAfterInstall) {
    Start-Process -FilePath $GuiExe -WorkingDirectory $InstallDir
}
