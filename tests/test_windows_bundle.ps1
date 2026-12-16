#requires -Version 7.0
# Run: pwsh -NoProfile -File tests/test_windows_bundle.ps1
[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
$repository = Split-Path -Parent $PSScriptRoot
$audit = Join-Path $repository 'scripts/test_windows_bundle.ps1'
$stage = Join-Path $repository 'scripts/stage_windows_desktop_bundle.ps1'
$installer = Join-Path $repository 'scripts/build_windows_installer.ps1'
$fixtureParent = [IO.Path]::GetFullPath((Join-Path $repository '.ci/windows-bundle-tests'))
$fixtureName = [guid]::NewGuid().ToString('N')
$fixtureRoot = Join-Path $fixtureParent $fixtureName
$cases = 0
function Assert-Rejected([scriptblock]$Action, [string]$Expected) {
    try { & $Action } catch {
        if ($_.Exception.Message -notlike "*$Expected*") { throw }
        return
    }
    throw "Expected rejection containing: $Expected"
}
function Write-Manifest([string]$Directory, [string[]]$Names) {
    $lines = foreach ($name in $Names) {
        $hash = (Get-FileHash -LiteralPath (Join-Path $Directory $name) -Algorithm SHA256).Hash.ToLowerInvariant()
        "$hash  $name"
    }
    Set-Content -LiteralPath (Join-Path $Directory 'manifest.sha256') -Value $lines -Encoding ascii
}
try {
    # These argument guards run before any build input is touched. Keep them
    # here so a future installer refactor cannot make accelerated payloads
    # silently available to NSIS/MSI or an online portable bundle.
    Assert-Rejected { & $installer -AllowAcceleratedPayload -Installer nsis } 'restricted to -Installer portable -WebView2Mode Managed'
    $cases++
    Assert-Rejected { & $installer -AllowAcceleratedPayload -Installer portable -WebView2Mode Online } 'Portable ZIP requires -WebView2Mode Managed'
    $cases++

    $app = Join-Path $fixtureRoot 'installed ALICE 图库'
    New-Item -ItemType Directory -Path $app -Force | Out-Null
    $crtNames = @('msvcp140.dll', 'msvcp140_1.dll', 'vcruntime140.dll', 'vcruntime140_1.dll')
    $ffmpegNames = @('avcodec-61.dll', 'avformat-61.dll', 'avutil-59.dll', 'swresample-5.dll', 'swscale-8.dll')
    $names = @('tagger_local_backend.exe', 'tagger_inference_worker.exe', 'onnxruntime.dll', 'Microsoft.Windows.AI.MachineLearning.dll', 'DirectML.dll') + $crtNames + $ffmpegNames
    foreach ($name in (@('alice-desktop.exe') + $names)) { Set-Content -LiteralPath (Join-Path $app $name) -Value "fixture $name" }
    Write-Manifest $app $names
    & $audit -ApplicationDirectory $app -SkipSidecarSmoke
    $cases++

    foreach ($name in @('LICENSE', 'NOTICE')) {
        Copy-Item -LiteralPath (Join-Path $repository $name) -Destination $app
    }
    $exceptionName = 'WINDOWS-ML-EXCEPTION.txt'
    Assert-Rejected { & $audit -ApplicationDirectory $app -SkipSidecarSmoke -RequireProjectNotices } $exceptionName
    $cases++
    Set-Content -LiteralPath (Join-Path $app $exceptionName) -Value 'wrong permission'
    Assert-Rejected { & $audit -ApplicationDirectory $app -SkipSidecarSmoke -RequireProjectNotices } 'differs from checkout'
    $cases++
    Copy-Item -LiteralPath (Join-Path $repository $exceptionName) -Destination $app -Force
    Assert-Rejected { & $audit -ApplicationDirectory $app -SkipSidecarSmoke -RequireProjectNotices } 'FFmpeg license'
    $notices = New-Item -ItemType Directory -Path (Join-Path $app 'notices')
    Set-Content -LiteralPath (Join-Path $notices 'ffmpeg.txt') -Value 'wrong license'
    Assert-Rejected { & $audit -ApplicationDirectory $app -SkipSidecarSmoke -RequireProjectNotices } 'FFmpeg license differs'
    Copy-Item -LiteralPath (Join-Path $repository 'scripts/licenses/windows/ffmpeg.txt') -Destination $notices -Force
    $cases += 2
    & $audit -ApplicationDirectory $app -SkipSidecarSmoke -RequireProjectNotices
    $cases++

    foreach ($name in @('DirectML.dll', 'tagger_inference_worker.exe')) {
        $source = Join-Path $app $name
        $saved = Join-Path $fixtureRoot $name
        Move-Item -LiteralPath $source -Destination $saved
        try {
            Write-Manifest $app ($names | Where-Object { $_ -ne $name })
            Assert-Rejected { & $audit -ApplicationDirectory $app -SkipSidecarSmoke } $name
            $cases++
        } finally { Move-Item -LiteralPath $saved -Destination $source }
        Assert-Rejected { & $audit -ApplicationDirectory $app -SkipSidecarSmoke } "Manifest does not list required artifact: $name"
        $cases++
        Write-Manifest $app $names
    }

    # Check the actual PE subsystem value, including rejection of a console
    # executable built with Release optimizations but the wrong subsystem.
    $desktopPe = [byte[]]::new(256)
    $desktopPe[0] = 0x4d; $desktopPe[1] = 0x5a; $desktopPe[0x3c] = 0x80
    $desktopPe[0x80] = 0x50; $desktopPe[0x81] = 0x45
    $subsystemOffset = 0x80 + 24 + 68
    $desktopPe[$subsystemOffset] = 2
    [IO.File]::WriteAllBytes((Join-Path $app 'alice-desktop.exe'), $desktopPe)
    & $audit -ApplicationDirectory $app -SkipSidecarSmoke -RequireGuiSubsystem
    $cases++
    $desktopPe[$subsystemOffset] = 3
    [IO.File]::WriteAllBytes((Join-Path $app 'alice-desktop.exe'), $desktopPe)
    Assert-Rejected { & $audit -ApplicationDirectory $app -SkipSidecarSmoke -RequireGuiSubsystem } 'must use the Windows GUI subsystem'
    $desktopPe[$subsystemOffset] = 2
    [IO.File]::WriteAllBytes((Join-Path $app 'alice-desktop.exe'), $desktopPe)
    $cases++

    $fixedFolder = Join-Path $app 'WebView2FixedRuntime'
    New-Item -ItemType Directory -Path $fixedFolder | Out-Null
    try {
        Assert-Rejected { & $audit -ApplicationDirectory $app -SkipSidecarSmoke } 'must not contain WebView2FixedRuntime'
        $cases++
    } finally { Remove-Item -LiteralPath $fixedFolder }

    foreach ($name in $crtNames) {
        $missingCrt = Join-Path $app $name
        $savedCrt = Join-Path $fixtureRoot $name
        Move-Item -LiteralPath $missingCrt -Destination $savedCrt
        try {
            Assert-Rejected { & $audit -ApplicationDirectory $app -SkipSidecarSmoke } "missing required runtime DLL: $name"
        } finally { Move-Item -LiteralPath $savedCrt -Destination $missingCrt }
        $cases++
    }
    Write-Manifest $app ($names | Where-Object { $_ -ne 'msvcp140.dll' })
    Assert-Rejected { & $audit -ApplicationDirectory $app -SkipSidecarSmoke } 'Manifest does not list required artifact: msvcp140.dll'
    Write-Manifest $app $names
    $cases++

    Assert-Rejected { & $audit -ApplicationDirectory $app -SkipSidecarSmoke -RequireBackend onnxCuda } 'cannot be combined'
    $cases++

    # Junction creation does not need Developer Mode or symlink privileges.
    $appAlias = Join-Path $fixtureRoot 'junction to application'
    New-Item -ItemType Junction -Path $appAlias -Target $app | Out-Null
    try {
        Assert-Rejected { & $audit -ApplicationDirectory $appAlias -SkipSidecarSmoke } 'reparse points'
    } finally { Remove-Item -LiteralPath $appAlias -Force }
    $cases++

    $externalDirectory = Join-Path $fixtureRoot 'external resources'
    New-Item -ItemType Directory -Path $externalDirectory | Out-Null
    $nestedAlias = Join-Path $app 'linked resources'
    New-Item -ItemType Junction -Path $nestedAlias -Target $externalDirectory | Out-Null
    try {
        Assert-Rejected { & $audit -ApplicationDirectory $app -SkipSidecarSmoke } 'reparse points'
    } finally { Remove-Item -LiteralPath $nestedAlias -Force }
    $cases++

    Add-Content -LiteralPath (Join-Path $app 'onnxruntime.dll') -Value 'changed'
    Assert-Rejected { & $audit -ApplicationDirectory $app -SkipSidecarSmoke } 'SHA-256 mismatch'
    Write-Manifest $app $names
    $cases++

    Add-Content -LiteralPath (Join-Path $app 'manifest.sha256') -Value (('0' * 64) + '  ..\escape.dll')
    Assert-Rejected { & $audit -ApplicationDirectory $app -SkipSidecarSmoke } 'Unsafe or duplicate'
    Write-Manifest $app $names
    $cases++

    Add-Content -LiteralPath (Join-Path $app 'manifest.sha256') -Value (('0' * 64) + '  ONNXRUNTIME.DLL')
    Assert-Rejected { & $audit -ApplicationDirectory $app -SkipSidecarSmoke } 'Unsafe or duplicate'
    Write-Manifest $app $names
    $cases++

    Add-Content -LiteralPath (Join-Path $app 'manifest.sha256') -Value (('0' * 64) + '  absent.dll')
    Assert-Rejected { & $audit -ApplicationDirectory $app -SkipSidecarSmoke } 'missing artifact'
    Write-Manifest $app $names
    $cases++

    Set-Content -LiteralPath (Join-Path $app 'stale_provider.dll') -Value 'stale'
    Assert-Rejected { & $audit -ApplicationDirectory $app -SkipSidecarSmoke } 'not listed in manifest'
    Remove-Item -LiteralPath (Join-Path $app 'stale_provider.dll')
    $cases++

    $modelDirectory = Join-Path $app 'models'
    New-Item -ItemType Directory -Path $modelDirectory | Out-Null
    Set-Content -LiteralPath (Join-Path $modelDirectory 'selected_tags.csv') -Value 'fixture'
    Assert-Rejected { & $audit -ApplicationDirectory $app -SkipSidecarSmoke } 'upstream model assets'
    Remove-Item -LiteralPath (Join-Path $modelDirectory 'selected_tags.csv')
    $cases++

    $manifestPath = Join-Path $app 'manifest.sha256'
    (Get-Content -LiteralPath $manifestPath) -replace 'tagger_local_backend.exe', 'tagger_local_backend-x86_64-pc-windows-msvc.exe' |
        Set-Content -LiteralPath $manifestPath
    Assert-Rejected { & $audit -ApplicationDirectory $app -SkipSidecarSmoke } 'Unsafe or duplicate'
    Write-Manifest $app $names
    $cases++

    $runtime = Join-Path $fixtureRoot 'ort/lib'
    $crt = Join-Path $fixtureRoot 'official x64 CRT'
    $payload = Join-Path $fixtureRoot 'payload'
    New-Item -ItemType Directory -Path $runtime, $crt -Force | Out-Null
    foreach ($name in $crtNames) { Copy-Item -LiteralPath (Join-Path $app $name) -Destination $crt }
    Get-ChildItem -LiteralPath $app -Filter '*.dll' |
        Where-Object { $crtNames -notcontains $_.Name -and $ffmpegNames -notcontains $_.Name } |
        ForEach-Object { Copy-Item -LiteralPath $_.FullName -Destination $runtime }
    $stageOptions = @{ BuildDirectory = $app; OnnxRuntimeRoot = (Split-Path -Parent $runtime); TauriDirectory = $payload; MsvcRuntimeDirectory = $crt }
    & $stage @stageOptions
    $stagedManifest = Get-Content -LiteralPath (Join-Path $payload 'resources/windows/runtime/manifest.sha256') -Raw
    if ($stagedManifest -notmatch '  tagger_local_backend\.exe' -or $stagedManifest -match 'windows-msvc') {
        throw 'Staging manifest must use the installed sidecar name'
    }
    $cases++

    foreach ($name in $crtNames) {
        if ($stagedManifest -notmatch ('  ' + [regex]::Escape($name) + '(\r?\n|$)')) {
            throw "Staging must include the app-local MSVC runtime in its manifest: $name"
        }
    }
    $cases++

    foreach ($name in $ffmpegNames) {
        $file = Join-Path $app $name
        $stagedFile = Join-Path $payload "resources/windows/runtime/lib/$name"
        if ((Get-FileHash $file).Hash -ne (Get-FileHash $stagedFile).Hash -or !$stagedManifest.Contains("  $name")) {
            throw "Staging omitted FFmpeg runtime: $name"
        }
        Move-Item -LiteralPath $file -Destination $fixtureRoot
        try {
            Assert-Rejected { & $stage @stageOptions } 'Required Windows bundle artifact is unavailable'
            if (-not (Test-Path -LiteralPath $stagedFile -PathType Leaf)) { throw 'Preflight removed a staged DLL' }
            Assert-Rejected { & $audit -ApplicationDirectory $app -SkipSidecarSmoke } "missing required runtime DLL: $name"
        } finally { Move-Item -LiteralPath (Join-Path $fixtureRoot $name) -Destination $file }
        $cases += 2
    }
    $savedCrt = Join-Path $fixtureRoot 'saved-msvcp140.dll'
    Move-Item -LiteralPath (Join-Path $crt 'msvcp140.dll') -Destination $savedCrt
    try {
        Assert-Rejected { & $stage @stageOptions } 'Required app-local MSVC runtime is unavailable'
        if ((Get-Content -LiteralPath (Join-Path $payload 'resources/windows/runtime/manifest.sha256') -Raw) -ne $stagedManifest) {
            throw 'An incomplete CRT must be rejected before changing existing staging'
        }
    } finally { Move-Item -LiteralPath $savedCrt -Destination (Join-Path $crt 'msvcp140.dll') }
    $cases++

    # The source itself is ordinary; its parent junction aliases staging.
    # Reject before stale-file cleanup can delete the source CRT DLLs.
    $crtAlias = Join-Path $fixtureRoot 'junction to staged runtime'
    New-Item -ItemType Junction -Path $crtAlias -Target (Join-Path $payload 'resources/windows/runtime') | Out-Null
    try {
        $aliasOptions = $stageOptions.Clone()
        $aliasOptions.MsvcRuntimeDirectory = Join-Path $crtAlias 'lib'
        Assert-Rejected { & $stage @aliasOptions } 'MSVC runtime source must not contain reparse points'
        foreach ($name in $crtNames) {
            if (-not (Test-Path -LiteralPath (Join-Path $aliasOptions.MsvcRuntimeDirectory $name) -PathType Leaf)) {
                throw "Rejected CRT alias must preserve existing source DLL: $name"
            }
        }
        if ((Get-Content -LiteralPath (Join-Path $payload 'resources/windows/runtime/manifest.sha256') -Raw) -ne $stagedManifest) {
            throw 'Rejected CRT alias must preserve the existing staging manifest'
        }
    } finally { Remove-Item -LiteralPath $crtAlias -Force }
    $cases++

    $staleStaged = Join-Path $payload 'resources/windows/runtime/lib/stale.dll'
    Set-Content -LiteralPath $staleStaged -Value 'previous GPU closure'
    & $stage @stageOptions
    if (Test-Path -LiteralPath $staleStaged) { throw 'Staging must remove stale runtime DLLs' }
    $cases++

    Assert-Rejected { & $stage -BuildDirectory $app -OnnxRuntimeRoot (Join-Path $payload 'resources/windows/runtime') -TauriDirectory $payload } 'must differ'
    $cases++
    Write-Host "Windows bundle script tests passed: $cases cases."
} finally {
    if ([IO.Path]::GetDirectoryName([IO.Path]::GetFullPath($fixtureRoot)) -ne $fixtureParent -or
        [IO.Path]::GetFileName($fixtureRoot) -ne $fixtureName) {
        throw "Refusing to clean an unexpected fixture directory: $fixtureRoot"
    }
    if (Test-Path -LiteralPath $fixtureRoot) { Remove-Item -LiteralPath $fixtureRoot -Recurse -Force }
}
