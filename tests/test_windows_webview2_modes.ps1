#requires -Version 7.0
<#
.SYNOPSIS
Check the Windows Evergreen WebView2 mode wiring without installing a bundle.
.DESCRIPTION
The Online and Offline modes are selected by Tauri bundle configuration. This
test verifies that the checked-in configuration keeps Online on the network
bootstrapper, Offline on the embedded Evergreen installer, and Managed on the
already-installed runtime path. It also exercises the installer argument guards
so a portable archive cannot silently claim to install Evergreen.

This is a packaging/configuration test. It does not download WebView2, remove
the system runtime, run an installer, or claim an Online/Offline GUI result.
#>
[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
if (-not $IsWindows) { throw 'Run these packaging tests on Windows.' }
$repository = Split-Path -Parent $PSScriptRoot
$installer = Join-Path $repository 'scripts/build_windows_installer.ps1'
$baseConfigPath = Join-Path $repository 'apps/desktop/src-tauri/tauri.windows.conf.json'
$offlineConfigPath = Join-Path $repository 'apps/desktop/src-tauri/windows/webview-offline.json'
$managedConfigPath = Join-Path $repository 'apps/desktop/src-tauri/windows/webview-managed.json'
$cases = 0

function Assert-Equal([object]$Actual, [object]$Expected, [string]$Message) {
    if ($Actual -ne $Expected) {
        throw "$Message (actual: '$Actual'; expected: '$Expected')"
    }
}
function Read-Json([string]$Path) {
    if (-not (Test-Path -LiteralPath $Path -PathType Leaf)) { throw "Missing WebView2 configuration: $Path" }
    return Get-Content -LiteralPath $Path -Raw | ConvertFrom-Json
}
function Assert-Rejected([scriptblock]$Action, [string]$Expected) {
    try { & $Action | Out-Null } catch {
        if ($_.Exception.Message -notlike "*$Expected*") { throw }
        return
    }
    throw "Expected rejection containing: $Expected"
}

$base = Read-Json $baseConfigPath
$offline = Read-Json $offlineConfigPath
$managed = Read-Json $managedConfigPath

Assert-Equal $base.bundle.windows.webviewInstallMode.type 'downloadBootstrapper' 'Online mode must use the Evergreen download bootstrapper'
Assert-Equal $base.bundle.windows.webviewInstallMode.silent $true 'Online bootstrapper must be silent'
$cases++

Assert-Equal $offline.bundle.windows.webviewInstallMode.type 'offlineInstaller' 'Offline mode must embed the Evergreen offline installer'
Assert-Equal $offline.bundle.windows.webviewInstallMode.silent $true 'Offline installer must be silent'
$offlineKeys = @($offline.bundle.windows.webviewInstallMode.PSObject.Properties.Name | Sort-Object)
Assert-Equal ($offlineKeys -join ',') 'silent,type' 'Offline mode must not invent an unsupported installer path option'
$cases++

Assert-Equal $managed.bundle.windows.webviewInstallMode.type 'skip' 'Managed mode must require an already-installed Evergreen runtime'
$cases++

# These guards run before build inputs are touched. They prove that an Online
# or Offline portable ZIP cannot be emitted while silently relying on a missing
# or separately-installed runtime.
Assert-Rejected { & $installer -Installer portable -WebView2Mode Online } 'Portable ZIP requires -WebView2Mode Managed'
$cases++
Assert-Rejected { & $installer -Installer portable -WebView2Mode Offline } 'Portable ZIP requires -WebView2Mode Managed'
$cases++

Write-Host "Windows Evergreen WebView2 mode wiring tests passed: $cases cases."
