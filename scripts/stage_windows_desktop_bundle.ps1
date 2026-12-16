[CmdletBinding()]
param(
    [string]$BuildDirectory = "",
    [string]$OnnxRuntimeRoot = "",
    [string]$TauriDirectory = "",
    [string]$MsvcRuntimeDirectory = ""
)

$ErrorActionPreference = "Stop"
$repositoryRoot = Split-Path -Parent $PSScriptRoot
if (-not $BuildDirectory) {
    $BuildDirectory = Join-Path $repositoryRoot "build-windows-release"
}
if (-not $OnnxRuntimeRoot) {
    $OnnxRuntimeRoot = Join-Path $repositoryRoot ".ci/onnxruntime-windows"
}
$tauriRoot = Join-Path $repositoryRoot "apps/desktop/src-tauri"
if ($TauriDirectory) { $tauriRoot = [System.IO.Path]::GetFullPath($TauriDirectory) }
$tauriRoot = [System.IO.Path]::GetFullPath($tauriRoot)
$binariesTarget = Join-Path $tauriRoot "binaries"
$sidecarTarget = Join-Path $tauriRoot "binaries/tagger_local_backend-x86_64-pc-windows-msvc.exe"
$workerTarget = Join-Path $tauriRoot "binaries/tagger_inference_worker-x86_64-pc-windows-msvc.exe"
$runtimeTarget = Join-Path $tauriRoot "resources/windows/runtime/lib"
$runtimeSource = [IO.Path]::GetFullPath((Join-Path $OnnxRuntimeRoot 'lib'))
if ([string]::Equals($runtimeSource.TrimEnd('\', '/'), $runtimeTarget.TrimEnd('\', '/'), [StringComparison]::OrdinalIgnoreCase)) {
    throw 'The ORT source directory must differ from the runtime staging directory.'
}
# An overridden output directory still owns only its binaries/runtime subtree.
# Refuse existing junctions/symlinks before stale-file cleanup or copying.
foreach ($relative in @('', 'binaries', 'resources', 'resources/windows', 'resources/windows/runtime', 'resources/windows/runtime/lib')) {
    $candidate = if ($relative) { Join-Path $tauriRoot $relative } else { $tauriRoot }
    if ((Test-Path -LiteralPath $candidate) -and ((Get-Item -LiteralPath $candidate -Force).Attributes -band [IO.FileAttributes]::ReparsePoint)) {
        throw "Staging directory must not be a reparse point: $candidate"
    }
}
$sidecarSource = Join-Path $BuildDirectory "tagger_local_backend.exe"
if (-not (Test-Path -LiteralPath $sidecarSource -PathType Leaf)) {
    $sidecarSource = Join-Path $BuildDirectory "Release/tagger_local_backend.exe"
}
$workerSource = Join-Path $BuildDirectory "tagger_inference_worker.exe"
if (-not (Test-Path -LiteralPath $workerSource -PathType Leaf)) {
    $workerSource = Join-Path $BuildDirectory "Release/tagger_inference_worker.exe"
}
$hasWorker = Test-Path -LiteralPath $workerSource -PathType Leaf

# Use the app-local dependencies resolved by vcpkg for this build. Do not
# collect unrelated DLLs from the build tree or the developer's PATH.
$ffmpegFiles = foreach ($name in Get-Content -LiteralPath (Join-Path $PSScriptRoot 'windows-ffmpeg-dlls.txt')) {
    Join-Path (Split-Path -Parent $sidecarSource) $name
}
foreach ($path in @(
    $sidecarSource
    $ffmpegFiles
    (Join-Path $OnnxRuntimeRoot "lib/onnxruntime.dll")
)) {
    if (-not (Test-Path -LiteralPath $path -PathType Leaf)) {
        throw "Required Windows bundle artifact is unavailable: $path"
    }
}
$hasWindowsMl = Test-Path -LiteralPath (Join-Path $OnnxRuntimeRoot "lib/Microsoft.Windows.AI.MachineLearning.dll") -PathType Leaf
$hasLegacyShared = Test-Path -LiteralPath (Join-Path $OnnxRuntimeRoot "lib/onnxruntime_providers_shared.dll") -PathType Leaf
if (-not $hasWindowsMl -and -not $hasLegacyShared) {
    throw "Required Windows runtime provider DLL is unavailable (expected Microsoft.Windows.AI.MachineLearning.dll or onnxruntime_providers_shared.dll) in $(Join-Path $OnnxRuntimeRoot 'lib')"
}
# The pinned ORT NuGet DLLs use /MD even when our sidecar uses /MT. Ship their
# x64 release CRT dependencies app-local so a clean Windows machine does not
# need the globally installed Visual C++ Redistributable from a developer PC.
$crtNames = @('msvcp140.dll', 'msvcp140_1.dll', 'vcruntime140.dll', 'vcruntime140_1.dll')
if (-not $MsvcRuntimeDirectory) {
    $redistRoots = @()
    if ($env:VCToolsRedistDir) { $redistRoots += $env:VCToolsRedistDir }
    $vswhere = Join-Path ([Environment]::GetFolderPath('ProgramFilesX86')) 'Microsoft Visual Studio/Installer/vswhere.exe'
    if (Test-Path -LiteralPath $vswhere -PathType Leaf) {
        $installations = @(& $vswhere -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath)
        foreach ($installation in $installations) {
            $msvcRoot = Join-Path $installation.Trim() 'VC/Redist/MSVC'
            $redistRoots += @(Get-ChildItem -LiteralPath $msvcRoot -Directory -ErrorAction SilentlyContinue |
                Where-Object { $_.Name -match '^\d+\.\d+\.\d+$' } |
                Sort-Object { [version]$_.Name } -Descending | Select-Object -ExpandProperty FullName)
        }
    }
    foreach ($redistRoot in $redistRoots) {
        $candidates = @(Get-ChildItem -LiteralPath (Join-Path $redistRoot 'x64') -Directory -Filter 'Microsoft.VC*.CRT' -ErrorAction SilentlyContinue)
        foreach ($candidate in $candidates) {
            $missing = @($crtNames | Where-Object { -not (Test-Path -LiteralPath (Join-Path $candidate.FullName $_) -PathType Leaf) })
            if (-not $missing.Count) { $MsvcRuntimeDirectory = $candidate.FullName; break }
        }
        if ($MsvcRuntimeDirectory) { break }
    }
}
if (-not $MsvcRuntimeDirectory) {
    throw 'The x64 Visual C++ release CRT was not found. Install the Visual Studio C++ redistributable build components or pass -MsvcRuntimeDirectory pointing to the official x64 Microsoft.VC*.CRT directory.'
}
$MsvcRuntimeDirectory = [IO.Path]::GetFullPath($MsvcRuntimeDirectory)
# A junction in any source ancestor can alias runtimeTarget despite a different
# lexical path. Reject it before cleanup can remove the DLLs we will copy.
$crtAncestor = $MsvcRuntimeDirectory
while ($crtAncestor) {
    if ((Test-Path -LiteralPath $crtAncestor) -and
        ((Get-Item -LiteralPath $crtAncestor -Force).Attributes -band [IO.FileAttributes]::ReparsePoint)) {
        throw "The MSVC runtime source must not contain reparse points: $crtAncestor"
    }
    $crtParent = Split-Path -Parent $crtAncestor
    if (-not $crtParent -or $crtParent -eq $crtAncestor) { break }
    $crtAncestor = $crtParent
}
if ([string]::Equals($MsvcRuntimeDirectory.TrimEnd('\', '/'), $runtimeTarget.TrimEnd('\', '/'), [StringComparison]::OrdinalIgnoreCase)) {
    throw 'The MSVC runtime source directory must differ from the runtime staging directory.'
}
foreach ($name in $crtNames) {
    $crtFile = Join-Path $MsvcRuntimeDirectory $name
    if (-not (Test-Path -LiteralPath $crtFile -PathType Leaf)) {
        throw "Required app-local MSVC runtime is unavailable: $crtFile"
    }
}
New-Item -ItemType Directory -Force -Path `
    $binariesTarget, $runtimeTarget | Out-Null
# Remove stale staged runtime files so a previous provider DLL cannot leak into
# the installer payload when the pinned ORT closure changes.
Get-ChildItem -LiteralPath $runtimeTarget -File -ErrorAction SilentlyContinue |
    ForEach-Object { Remove-Item -LiteralPath $_.FullName -Force }
Copy-Item -Force -LiteralPath $sidecarSource -Destination $sidecarTarget
if ($hasWorker) {
    Copy-Item -Force -LiteralPath $workerSource -Destination $workerTarget
}
# Keep optional providers and their adjacent dependencies. Use one official
# release CRT set even if an ORT directory contains an older partial CRT copy.
Get-ChildItem -LiteralPath $runtimeSource -Filter '*.dll' -File |
    ForEach-Object { Copy-Item -LiteralPath $_.FullName -Destination $runtimeTarget -Force }
Copy-Item -LiteralPath $ffmpegFiles -Destination $runtimeTarget -Force
foreach ($name in $crtNames) {
    Copy-Item -LiteralPath (Join-Path $MsvcRuntimeDirectory $name) -Destination $runtimeTarget -Force
}
$runtimeFiles = @(Get-ChildItem -LiteralPath $runtimeTarget -Filter '*.dll' -File | Sort-Object Name)
$manifestTarget = Join-Path $tauriRoot "resources/windows/runtime/manifest.sha256"
$stagedBinaries = @($sidecarTarget)
if ($hasWorker) { $stagedBinaries += $workerTarget }
$manifestEntries = ($stagedBinaries + @($runtimeFiles | ForEach-Object { Join-Path $runtimeTarget $_.Name })) |
    ForEach-Object {
        $hash = (Get-FileHash -Algorithm SHA256 -LiteralPath $_).Hash.ToLowerInvariant()
        # Tauri strips the target triple from externalBin when installing it.
        $installedName = if ($_ -eq $sidecarTarget) {
            'tagger_local_backend.exe'
        } elseif ($hasWorker -and $_ -eq $workerTarget) {
            'tagger_inference_worker.exe'
        } else {
            [IO.Path]::GetFileName($_)
        }
        "$hash  $installedName"
    }
Set-Content -LiteralPath $manifestTarget -Value $manifestEntries -Encoding ascii
Write-Host "Staged Windows sidecar and $($runtimeFiles.Count) runtime DLLs."
Write-Host "App-local MSVC runtime: $MsvcRuntimeDirectory"
Write-Host "Wrote SHA-256 manifest: $manifestTarget"
