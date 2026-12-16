#requires -Version 7.0
<#
.SYNOPSIS
Audit a Windows portable/installed application directory.
.DESCRIPTION
Checks the desktop executable, external sidecar, staged ORT DLL closure and
SHA-256 manifest. The check never writes to or removes the application
directory. By default it launches a copied sidecar in an isolated Unicode
temporary directory; use -SkipSidecarSmoke when binaries cannot be executed.
Use -RequireBackend onnxCuda on a GPU-equipped host to require the runtime
capability probe to pass. This does not replace inference with a real model.
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [string]$ApplicationDirectory,
    [switch]$SkipSidecarSmoke,
    [ValidateRange(1, 300)][int]$SmokeTimeoutSeconds = 30,
    [string[]]$RequireBackend = @(),
    [switch]$RequireGuiSubsystem,
    [switch]$RequireProjectNotices,
    [ValidateSet('Installed')][string]$WebView2Mode = 'Installed'
)

$ErrorActionPreference = 'Stop'
if (-not $IsWindows) { throw 'Run this script in PowerShell 7 on Windows.' }
if ($SkipSidecarSmoke -and $RequireBackend.Count -gt 0) {
    throw '-RequireBackend cannot be combined with -SkipSidecarSmoke.'
}
$application = [IO.Path]::GetFullPath($ApplicationDirectory)
if (-not (Test-Path -LiteralPath $application -PathType Container)) {
    throw "Application directory does not exist: $application"
}
# Inspect the root before walking or hashing the payload: a junction supplied as
# the application directory is not included by Get-ChildItem -Recurse.
if ((Get-Item -LiteralPath $application -Force).Attributes -band [IO.FileAttributes]::ReparsePoint) {
    throw 'Windows bundle must contain regular files and directories, without reparse points'
}
$bundleEntries = @(Get-ChildItem -LiteralPath $application -Recurse -Force)
if ($bundleEntries | Where-Object { $_.Attributes -band [IO.FileAttributes]::ReparsePoint }) {
    throw 'Windows bundle must contain regular files and directories, without reparse points'
}
if (Test-Path -LiteralPath (Join-Path $application 'WebView2FixedRuntime')) {
    throw 'Evergreen packages must not contain WebView2FixedRuntime.'
}

function Find-FirstFile([string[]]$Names, [string]$Description) {
    foreach ($name in $Names) {
        $candidate = Join-Path $application $name
        if (Test-Path -LiteralPath $candidate -PathType Leaf) { return $candidate }
    }
    throw "Windows bundle is missing $Description ($($Names -join ', '))"
}

if ($RequireProjectNotices) {
    $repository = Split-Path -Parent $PSScriptRoot
    foreach ($name in @('LICENSE', 'NOTICE', 'WINDOWS-ML-EXCEPTION.txt')) {
        $path = Find-FirstFile @($name) 'project license or notice'
        $expected = Join-Path $repository $name
        if ((Get-Item -LiteralPath $path).Length -eq 0 -or
            (Get-FileHash -LiteralPath $path).Hash -ne (Get-FileHash -LiteralPath $expected).Hash) {
            throw "Project notice differs from checkout: $name"
        }
    }
    $lgpl = Find-FirstFile @('notices/ffmpeg.txt') 'FFmpeg license'
    $expected = Join-Path $PSScriptRoot 'licenses/windows/ffmpeg.txt'
    if ((Get-Content -LiteralPath $lgpl -Raw) -creplace "`r`n", "`n" -cne
        ((Get-Content -LiteralPath $expected -Raw) -creplace "`r`n", "`n")) {
        throw 'FFmpeg license differs from checkout'
    }
}
$main = Find-FirstFile @('alice-desktop.exe') 'desktop executable'
if ($RequireGuiSubsystem) {
    $stream = [IO.File]::OpenRead($main)
    $reader = [IO.BinaryReader]::new($stream)
    try {
        if ($reader.ReadUInt16() -ne 0x5A4D) { throw 'Desktop executable has an invalid DOS header.' }
        $stream.Position = 0x3c
        $peOffset = $reader.ReadUInt32()
        $stream.Position = $peOffset
        if ($reader.ReadUInt32() -ne 0x4550) { throw 'Desktop executable has an invalid PE header.' }
        $stream.Position = $peOffset + 24 + 68
        if ($reader.ReadUInt16() -ne 2) {
            throw 'Release desktop executable must use the Windows GUI subsystem (2), without a startup console.'
        }
    } finally { $reader.Dispose() }
    Write-Host 'Verified desktop Windows GUI subsystem (no startup console).'
}
$sidecar = Find-FirstFile @('tagger_local_backend.exe') 'sidecar executable'
$manifest = Find-FirstFile @('manifest.sha256') 'runtime manifest'
# ORT must be beside the sidecar; PATH alone cannot override the Windows ORT shim.
$runtime = $application
# ORT's /MD dependency must be present even on build hosts that already have
# the VC++ Redistributable in System32 and therefore pass a launch smoke.
$hasWindowsMl = Test-Path -LiteralPath (Join-Path $runtime 'Microsoft.Windows.AI.MachineLearning.dll') -PathType Leaf
$requiredRuntime = @('onnxruntime.dll',
    'msvcp140.dll', 'msvcp140_1.dll', 'vcruntime140.dll', 'vcruntime140_1.dll')
if ($hasWindowsMl) {
    $requiredRuntime += @('Microsoft.Windows.AI.MachineLearning.dll', 'DirectML.dll')
} else {
    $requiredRuntime += 'onnxruntime_providers_shared.dll'
}
$requiredRuntime += Get-Content -LiteralPath (Join-Path $PSScriptRoot 'windows-ffmpeg-dlls.txt')
foreach ($name in $requiredRuntime) {
    if (-not (Test-Path -LiteralPath (Join-Path $runtime $name) -PathType Leaf)) {
        throw "Windows bundle is missing required runtime DLL: $name"
    }
}

$entries = @{}
$manifestLines = Get-Content -LiteralPath $manifest
foreach ($line in $manifestLines) {
    if ([string]::IsNullOrWhiteSpace($line)) { continue }
    if ($line -notmatch '^([0-9a-fA-F]{64})\s{2}([^\s]+)$') {
        throw "Invalid SHA-256 manifest entry: $line"
    }
    $name = $Matches[2]
    $hash = $Matches[1].ToLowerInvariant()
    if ($name -notmatch '^(tagger_local_backend\.exe|tagger_inference_worker\.exe|[a-zA-Z0-9][a-zA-Z0-9._-]*\.dll)$' -or $entries.ContainsKey($name)) {
        throw "Unsafe or duplicate manifest entry: $name"
    }
    $entries[$name.ToLowerInvariant()] = $hash
}
$requiredArtifacts = @([IO.Path]::GetFileName($sidecar)) + $requiredRuntime
$worker = 'tagger_inference_worker.exe'
if ($hasWindowsMl -or (Test-Path -LiteralPath (Join-Path $application $worker))) {
    $requiredArtifacts += $worker
}
foreach ($required in $requiredArtifacts) {
    if (-not $entries.ContainsKey($required.ToLowerInvariant())) {
        throw "Manifest does not list required artifact: $required"
    }
}

foreach ($entry in $entries.GetEnumerator()) {
    $candidate = Join-Path $application $entry.Key
    if (-not (Test-Path -LiteralPath $candidate -PathType Leaf)) { throw "Manifest lists missing artifact: $($entry.Key)" }
    $actual = (Get-FileHash -Algorithm SHA256 -LiteralPath $candidate).Hash.ToLowerInvariant()
    if ($actual -ne $entry.Value) { throw "SHA-256 mismatch for $($entry.Key)" }
}
foreach ($dll in Get-ChildItem -LiteralPath $runtime -Filter '*.dll' -File) {
    if (-not $entries.ContainsKey($dll.Name)) { throw "Artifact is not listed in manifest: $($dll.Name)" }
}

$modelExtensions = @('.onnx', '.onnx_data', '.safetensors', '.pt', '.pth', '.ckpt', '.engine', '.plan')
$modelFiles = $bundleEntries | Where-Object {
    -not $_.PSIsContainer -and ($modelExtensions -contains $_.Extension.ToLowerInvariant() -or $_.Name -ieq 'selected_tags.csv' -or $_.Name -ilike '*.onnx.data')
}
if ($modelFiles) { throw "Windows bundle contains upstream model assets: $($modelFiles.Name -join ', ')" }

if (-not $SkipSidecarSmoke) {
    & (Join-Path $PSScriptRoot 'test_windows_sidecar.ps1') -Sidecar $sidecar -RuntimeDirectory $runtime -TimeoutSeconds $SmokeTimeoutSeconds -RequireBackend $RequireBackend
}
Write-Host "Windows bundle audit passed: $application"
Write-Host "Verified $($entries.Count) manifest artifacts and runtime directory $runtime"
