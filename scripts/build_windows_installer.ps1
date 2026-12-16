#Requires -Version 7.0
[CmdletBinding()]
param(
    [ValidateSet('Release', 'Debug')][string]$Profile = 'Release',
    [ValidateSet('nsis', 'msi', 'portable')][string]$Installer = 'nsis',
    [ValidateSet('Online', 'Offline', 'Managed')][string]$WebView2Mode = 'Online',
    [string]$OnnxRuntimeRoot = '',
    [string]$BuildDirectory = '',
    [string]$MsvcRuntimeDirectory = '',
    [ValidateSet('lzma', 'zlib')][string]$NsisCompression,
    [string]$VcpkgShareDirectory = '',
    [switch]$AllowAcceleratedPayload
)

$ErrorActionPreference = 'Stop'
function Resolve-InstallerPath([string]$Path, [string]$Root) {
    $absolute = [IO.Path]::GetFullPath($Path)
    $rootPrefix = [IO.Path]::GetFullPath($Root).TrimEnd([char]92, [char]47) + [IO.Path]::DirectorySeparatorChar
    if (-not $absolute.StartsWith($rootPrefix, [StringComparison]::OrdinalIgnoreCase)) {
        throw "Installer file is outside its expected root: $absolute ($Root)"
    }
    # GetFullPath normalizes '..' but does not resolve junctions. Reject them
    # in every existing ancestor before moving or replacing an output file.
    $ancestor = $absolute
    while ($ancestor) {
        if ((Test-Path -LiteralPath $ancestor) -and
            ((Get-Item -LiteralPath $ancestor -Force).Attributes -band [IO.FileAttributes]::ReparsePoint)) {
            throw "Installer path contains a reparse point: $ancestor"
        }
        $parent = Split-Path -Parent $ancestor
        if (-not $parent -or $parent -eq $ancestor) { break }
        $ancestor = $parent
    }
    return $absolute
}

if (-not $IsWindows) { throw 'This installer build requires Windows.' }
if ($Installer -eq 'portable' -and $WebView2Mode -ne 'Managed') {
    throw 'Portable ZIP requires -WebView2Mode Managed: WebView2 must already be installed.'
}
if ($AllowAcceleratedPayload -and ($Installer -ne 'portable' -or $WebView2Mode -ne 'Managed')) {
    throw '-AllowAcceleratedPayload is restricted to -Installer portable -WebView2Mode Managed.'
}
$targetTriple = 'x86_64-pc-windows-msvc'
if ($env:CARGO_BUILD_TARGET -and $env:CARGO_BUILD_TARGET -ne $targetTriple) {
    throw "Windows bundle staging currently supports $targetTriple only. Remove or update CARGO_BUILD_TARGET."
}
$repositoryRoot = Split-Path -Parent $PSScriptRoot
$desktopRoot = Join-Path $repositoryRoot 'apps/desktop'
$tauriRoot = Join-Path $desktopRoot 'src-tauri'
$cli = Join-Path $desktopRoot 'node_modules/@tauri-apps/cli/tauri.js'
if (-not (Test-Path -LiteralPath $cli -PathType Leaf)) {
    throw 'Install the desktop dependencies first: npm ci --prefix apps/desktop'
}
if ($BuildDirectory -and -not $OnnxRuntimeRoot) {
    throw '-BuildDirectory requires -OnnxRuntimeRoot to stage a complete sidecar/runtime pair.'
}
if ($MsvcRuntimeDirectory -and -not $OnnxRuntimeRoot) {
    throw '-MsvcRuntimeDirectory requires -OnnxRuntimeRoot to stage the selected runtime closure.'
}
if ($NsisCompression -and $Installer -ne 'nsis') {
    throw '-NsisCompression requires -Installer nsis.'
}
if ($VcpkgShareDirectory -and -not $OnnxRuntimeRoot) {
    throw '-VcpkgShareDirectory requires -OnnxRuntimeRoot for matching Windows ML notices.'
}
$runRoot = Join-Path $repositoryRoot ('.ci/windows-installers/' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $runRoot -Force | Out-Null
$lockPath = Join-Path $repositoryRoot '.ci/windows-installers/build.lock'
try {
    $buildLock = [IO.File]::Open($lockPath, [IO.FileMode]::OpenOrCreate, [IO.FileAccess]::ReadWrite, [IO.FileShare]::None)
} catch { throw 'Another Windows installer build is using this workspace.' }

$buildCompleted = $false
try {
    $payloadRoot = $tauriRoot
    if ($OnnxRuntimeRoot) {
        if (-not $BuildDirectory) { $BuildDirectory = Join-Path $repositoryRoot 'build-windows-host-clean' }
        $payloadRoot = Join-Path $runRoot 'payload'
        & (Join-Path $PSScriptRoot 'stage_windows_desktop_bundle.ps1') `
            -BuildDirectory $BuildDirectory -OnnxRuntimeRoot $OnnxRuntimeRoot -TauriDirectory $payloadRoot `
            -MsvcRuntimeDirectory $MsvcRuntimeDirectory
    }
    $runtimeRoot = Join-Path $payloadRoot 'resources/windows/runtime'
    $sidecar = Join-Path $payloadRoot 'binaries/tagger_local_backend-x86_64-pc-windows-msvc.exe'
    $worker = Join-Path $payloadRoot 'binaries/tagger_inference_worker-x86_64-pc-windows-msvc.exe'
    $hasWorker = Test-Path -LiteralPath $worker -PathType Leaf
    foreach ($required in @($sidecar, (Join-Path $runtimeRoot 'manifest.sha256'), (Join-Path $runtimeRoot 'lib/onnxruntime.dll'))) {
        if (-not (Test-Path -LiteralPath $required -PathType Leaf)) {
            throw "Missing installer input: $required. Run build_windows_host.ps1 first."
        }
    }
    $runtimeFiles = @(Get-ChildItem -LiteralPath (Join-Path $runtimeRoot 'lib') -Filter '*.dll' -File)
    if ($Installer -eq 'nsis' -and $runtimeFiles.Name -contains 'Microsoft.Windows.AI.MachineLearning.dll') {
        if (-not $VcpkgShareDirectory) { throw 'Windows ML NSIS requires -VcpkgShareDirectory and -OnnxRuntimeRoot for component terms.' }
        & (Join-Path $PSScriptRoot 'stage_windows_ml_nsis.ps1') -RunRoot $runRoot
    }
    foreach ($name in Get-Content -LiteralPath (Join-Path $PSScriptRoot 'windows-ffmpeg-dlls.txt')) {
        $file = Join-Path $runtimeRoot "lib/$name"
        if (-not (Test-Path -LiteralPath $file -PathType Leaf)) {
            throw "Missing FFmpeg DLL: $name. Rebuild and stage with x64-windows-alice."
        }
        if ($VcpkgShareDirectory) {
            $original = Join-Path $VcpkgShareDirectory "../bin/$name"
            if ((Get-FileHash -LiteralPath $file).Hash -ne (Get-FileHash -LiteralPath $original).Hash) {
                throw "Staged FFmpeg DLL differs from the specified vcpkg installation: $name"
            }
        }
    }
    # Standard Windows installers ship Windows ML (+ DirectML fallback) and reject
    # accidental vendor CUDA/TensorRT/ROCm DLL leaks from developer environments.
    $acceleratedNames = @('onnxruntime_providers_cuda.dll', 'onnxruntime_providers_tensorrt.dll',
        'onnxruntime_providers_rocm.dll',
        'cublas*.dll', 'cudnn*.dll', 'nvrtc*.dll')
    $acceleratedFiles = @($runtimeFiles | Where-Object {
        $name = $_.Name.ToLowerInvariant()
        $matched = $false
        foreach ($pattern in $acceleratedNames) {
            if ($name -like $pattern) {
                $matched = $true
                break
            }
        }
        $matched
    })
    if ($acceleratedFiles.Count -gt 0 -and -not $AllowAcceleratedPayload) {
        $names = ($acceleratedFiles | Select-Object -ExpandProperty Name) -join ', '
        throw "Accelerated Windows runtime detected ($names). The first installer payload is CPU-only; pass -AllowAcceleratedPayload only for an explicitly managed portable build."
    }
    if ($acceleratedFiles.Count -gt 0 -and $Installer -ne 'portable') {
        throw "Accelerated payloads are supported only by an explicitly managed portable build; NSIS/MSI remain CPU-only."
    }
    $payloadBytes = ($runtimeFiles | Measure-Object -Property Length -Sum).Sum + (Get-Item -LiteralPath $sidecar).Length
    if ($hasWorker) { $payloadBytes += (Get-Item -LiteralPath $worker).Length }
    # NSIS 3.x uses a 32-bit mapped input stream. Reserve room for the desktop
    # executable and optional WebView2 offline installer; compressed size is irrelevant.
    if ($Installer -eq 'nsis' -and $payloadBytes -gt 1800MB) {
        $payloadGiB = [math]::Round($payloadBytes / 1GB, 2)
        throw "NSIS input is $payloadGiB GiB, exceeding this build's 1800 MiB dependency budget. Use -Installer portable -WebView2Mode Managed for the full CUDA runtime, or explicitly select a CPU -OnnxRuntimeRoot for a smaller NSIS installer."
    }

    # JSON Merge Patch removes the normal resource globs before adding the chosen
    # payload. An optional CPU/alternate ORT build never changes dev CUDA staging.
    $resources = @{}
    $windowsConfig = Get-Content -LiteralPath (Join-Path $tauriRoot 'tauri.windows.conf.json') -Raw | ConvertFrom-Json -AsHashtable
    foreach ($key in $windowsConfig.bundle.resources.Keys) { $resources[$key] = $null }
    $resources[((Join-Path $runtimeRoot 'lib/*.dll') -replace '\\', '/')] = ''
    $resources[((Join-Path $runtimeRoot 'manifest.sha256') -replace '\\', '/')] = 'manifest.sha256'
    $projectNotices = @('LICENSE', 'NOTICE', 'WINDOWS-ML-EXCEPTION.txt')
    foreach ($noticeName in $projectNotices) {
        $noticePath = Join-Path $repositoryRoot $noticeName
        if (-not (Test-Path -LiteralPath $noticePath -PathType Leaf)) {
            throw "Required distribution notice is missing: $noticeName"
        }
        $resources[($noticePath -replace '\\', '/')] = $noticeName
    }
    $noticeFiles = @()
    if ($VcpkgShareDirectory) {
        if ($runtimeFiles.Name -notcontains 'Microsoft.Windows.AI.MachineLearning.dll') {
            throw 'Windows ML notices require a Windows ML payload.'
        }
        $notices = Join-Path $runRoot 'notices'
        & python (Join-Path $PSScriptRoot 'stage_windows_notices.py') --sdk $OnnxRuntimeRoot --share $VcpkgShareDirectory --output $notices
        if ($LASTEXITCODE -ne 0) { throw 'Failed to collect Windows distribution notices.' }
        if ($Installer -eq 'nsis') {
            Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'licenses/windows/nsis.txt') -Destination $notices
        }
        $runtimeInfo = @(
            'Windows system libraries are supplied by Windows and remain subject to its terms.',
            'App-local Visual C++ runtime files are subject to Microsoft Visual Studio redistribution terms.',
            'https://visualstudio.microsoft.com/license-terms/',
            'https://learn.microsoft.com/en-us/visualstudio/releases/2026/redistribution',
            'Microsoft Edge WebView2 Runtime: see NOTICE for SmartScreen data collection.',
            "WebView2 mode: $WebView2Mode"
        )
        foreach ($dll in $runtimeFiles) { $runtimeInfo += "$($dll.Name) $($dll.VersionInfo.FileVersion)" }
        $runtimeInfo | Set-Content -LiteralPath (Join-Path $notices 'windows-runtime.txt') -Encoding utf8NoBOM
        $noticeFiles = @(Get-ChildItem -LiteralPath $notices -File)
    } else {
        $noticeFiles = @(Get-Item -LiteralPath (Join-Path $PSScriptRoot 'licenses/windows/ffmpeg.txt'))
    }
    foreach ($notice in $noticeFiles) {
        $resources[($notice.FullName -replace '\\', '/')] = "notices/$($notice.Name)"
    }
    $externalBins = @(((Join-Path $payloadRoot 'binaries/tagger_local_backend') -replace '\\', '/'))
    if ($hasWorker) {
        $externalBins += ((Join-Path $payloadRoot 'binaries/tagger_inference_worker') -replace '\\', '/')
    }
    $override = @{
        bundle = @{
            resources = $resources
            externalBin = $externalBins
        }
    }
    if ($Installer -eq 'nsis' -and $runtimeFiles.Name -contains 'Microsoft.Windows.AI.MachineLearning.dll') {
        $terms = Join-Path $notices 'microsoft-components.txt'
        $override.bundle.licenseFile = $terms
        $override.bundle.windows = @{ nsis = @{ installerHooks = 'windows/component-terms.nsh' } }
    }
    if ($NsisCompression) {
        if (-not $override.bundle.ContainsKey('windows')) { $override.bundle.windows = @{ nsis = @{} } }
        $override.bundle.windows.nsis.compression = $NsisCompression.ToLowerInvariant()
    }
    $overridePath = Join-Path $runRoot 'payload.json'
    $override | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath $overridePath -Encoding utf8NoBOM
    $configuration = @('--config', $overridePath)
    if ($WebView2Mode -ne 'Online') {
        $configuration += @('--config', (Join-Path $tauriRoot "windows/webview-$($WebView2Mode.ToLowerInvariant()).json"))
    }
    $mode = @()
    if ($Profile -eq 'Debug') { $mode += '--debug' }

    $applicationRoot = $null
    $isolatedDllRoot = $null
    $isolatedDlls = @()
    $cleanupException = $null
    Push-Location $desktopRoot
    try {
        Push-Location $tauriRoot
        try {
            # Cargo discovers .cargo/config.toml from its working directory,
            # not from --manifest-path. Match Tauri's Cargo invocation here.
            $metadata = & cargo metadata --locked --no-deps --format-version 1
            if ($LASTEXITCODE -ne 0) { throw 'Cannot determine Cargo target directory.' }
        } finally { Pop-Location }
        # An explicit target keeps Cargo config, environment and Tauri bundling
        # aligned with the architecture of the staged sidecar. Metadata still
        # respects a custom target-dir, but never includes this triple itself.
        $targetRoot = Join-Path ($metadata | ConvertFrom-Json).target_directory $targetTriple
        $applicationRoot = Join-Path $targetRoot $Profile.ToLowerInvariant()
        & node $cli build --no-bundle --ci --target $targetTriple @mode @configuration -- --locked
        if ($LASTEXITCODE -ne 0) { throw "Tauri application build failed ($LASTEXITCODE)." }

        # Tauri's MSI bundler also collects DLLs beside the executable. Isolate
        # all unselected files, including unknown user output, for every mode.
        # Move only these files; selected runtime DLLs need no second backup.
        $isolatedDllRoot = Resolve-InstallerPath (Join-Path $runRoot 'cargo-output-isolated') $runRoot
        New-Item -ItemType Directory -Path $isolatedDllRoot -Force | Out-Null
        $selectedDllNames = @($runtimeFiles.Name)
        $existingDlls = @(Get-ChildItem -LiteralPath $applicationRoot -Filter '*.dll' -File -Force)
        foreach ($dll in $existingDlls) {
            $source = Resolve-InstallerPath $dll.FullName $targetRoot
            if ($selectedDllNames -notcontains $dll.Name) {
                $backup = Resolve-InstallerPath (Join-Path $isolatedDllRoot $dll.Name) $runRoot
                Move-Item -LiteralPath $source -Destination $backup
                $isolatedDlls += $dll.Name
            }
        }
        Get-ChildItem -LiteralPath (Join-Path $runtimeRoot 'lib') -Filter '*.dll' -File |
            Copy-Item -Destination $applicationRoot -Force

        # Reconstruct the exact files passed to the bundler and audit this layout.
        # Do not copy unrelated DLLs left in Cargo's shared output by earlier builds.
        $auditRoot = Join-Path $runRoot 'application'
        New-Item -ItemType Directory -Path $auditRoot | Out-Null
        Copy-Item -LiteralPath (Join-Path $applicationRoot 'alice-desktop.exe') -Destination $auditRoot
        Copy-Item -LiteralPath $sidecar -Destination (Join-Path $auditRoot 'tagger_local_backend.exe')
        if ($hasWorker) {
            Copy-Item -LiteralPath $worker -Destination (Join-Path $auditRoot 'tagger_inference_worker.exe')
        }
        Copy-Item -LiteralPath (Join-Path $runtimeRoot 'manifest.sha256') -Destination $auditRoot
        foreach ($noticeName in $projectNotices) {
            Copy-Item -LiteralPath (Join-Path $repositoryRoot $noticeName) -Destination $auditRoot
        }
        Get-ChildItem -LiteralPath $applicationRoot -Filter '*.dll' -File -Force |
            Copy-Item -Destination $auditRoot
        if ($noticeFiles.Count) {
            $auditNotices = New-Item -ItemType Directory -Path (Join-Path $auditRoot 'notices')
            $noticeFiles | Copy-Item -Destination $auditNotices.FullName
        }
        $auditOptions = @{ ApplicationDirectory = $auditRoot; RequireProjectNotices = $true }
        if ($Profile -eq 'Release') { $auditOptions.RequireGuiSubsystem = $true }
        & (Join-Path $PSScriptRoot 'test_windows_bundle.ps1') @auditOptions

        if ($Installer -eq 'portable') {
            $version = (Get-Content -LiteralPath (Join-Path $tauriRoot 'tauri.conf.json') -Raw | ConvertFrom-Json).version
            $archive = Join-Path $runRoot "ALICE_${version}_x64_$($Profile.ToLowerInvariant())-portable.zip"
            [IO.Compression.ZipFile]::CreateFromDirectory($auditRoot, $archive, [IO.Compression.CompressionLevel]::Optimal, $false)
            Write-Host "Portable ZIP (requires an installed WebView2 Runtime): $archive"
            $buildCompleted = $true
            return
        }

        $bundleStarted = [DateTime]::UtcNow
        $bundleLog = Join-Path $runRoot 'bundle.log'
        & node $cli bundle --ci --verbose --bundles $Installer --target $targetTriple @mode @configuration 2>&1 |
            Tee-Object -FilePath $bundleLog
        if ($LASTEXITCODE -ne 0) { throw "Tauri $Installer bundling failed ($LASTEXITCODE)." }
        if ($override.bundle.licenseFile) {
            $definitionPath = Join-Path $applicationRoot 'nsis/x64/installer.nsi'
            if ((Get-Item -LiteralPath $definitionPath).LastWriteTimeUtc -lt $bundleStarted.AddSeconds(-2)) {
                throw 'NSIS definition was not regenerated.'
            }
            & python (Join-Path $PSScriptRoot 'check_windows_terms.py') $auditRoot --definition $definitionPath
            if ($LASTEXITCODE -ne 0) { throw 'NSIS agreement audit failed.' }
            Copy-Item -LiteralPath $definitionPath -Destination $runRoot
            Copy-Item -LiteralPath (Join-Path $applicationRoot 'nsis/x64/license_file') -Destination $runRoot
            # Publish the same readable agreement alongside the installer so
            # users and mirrors can inspect it before downloading the binary.
            Copy-Item -LiteralPath (Join-Path $auditRoot 'notices/microsoft-components.txt') -Destination $runRoot
        }
        $suffix = if ($Installer -eq 'msi') { '*.msi' } else { '*-setup.exe' }
        $artifacts = @(Get-ChildItem -LiteralPath (Join-Path $applicationRoot "bundle/$Installer") -Filter $suffix -File |
            Where-Object { $_.LastWriteTimeUtc -ge $bundleStarted.AddSeconds(-2) })
        if (-not $artifacts.Count) { throw 'Bundler reported success without producing a new installer.' }
        $artifacts | Copy-Item -Destination $runRoot
        Write-Host "Installer and audited payload: $runRoot"
        Write-Host "Profile=$Profile; installer=$Installer; WebView2=$WebView2Mode"
        $buildCompleted = $true
    } finally {
        # tauri-build copies resources into Cargo's output. Restore normal dev
        # staging after a one-off runtime choice (for example a CPU installer).
        try {
        if ($applicationRoot -and (Test-Path -LiteralPath $applicationRoot) -and $isolatedDllRoot) {
            # Restore every file we touched. Generated selected DLLs are known
            # build artifacts and may be removed; unknown files created by a
            # bundler are left untouched to avoid deleting user output.
            foreach ($name in $isolatedDlls) {
                $target = Resolve-InstallerPath (Join-Path $applicationRoot $name) $targetRoot
                $backup = Resolve-InstallerPath (Join-Path $isolatedDllRoot $name) $runRoot
                if (Test-Path -LiteralPath $target -PathType Leaf) {
                    $conflict = Resolve-InstallerPath (Join-Path $runRoot ("restored-conflict-$name")) $runRoot
                    Move-Item -LiteralPath $target -Destination $conflict -Force
                    Write-Warning "Preserved bundler-created DLL conflict at $conflict"
                }
                if (Test-Path -LiteralPath $backup -PathType Leaf) { Move-Item -LiteralPath $backup -Destination $target }
            }
            if ($OnnxRuntimeRoot) {
                $normalRuntime = Join-Path $tauriRoot 'resources/windows/runtime/lib'
                $normalManifest = Join-Path $tauriRoot 'resources/windows/runtime/manifest.sha256'
                $normalSidecar = Join-Path $tauriRoot 'binaries/tagger_local_backend-x86_64-pc-windows-msvc.exe'
                if ((Test-Path -LiteralPath $normalRuntime -PathType Container) -and
                    (Test-Path -LiteralPath $normalManifest -PathType Leaf) -and
                    (Test-Path -LiteralPath $normalSidecar -PathType Leaf)) {
                # Copying the normal closure alone leaves alternate providers
                # behind (for example CUDA DLLs after restoring CPU staging).
                # Remove only files introduced by this build, never arbitrary
                # files in Cargo's output directory.
                    $normalFiles = @(Get-ChildItem -LiteralPath $normalRuntime -Filter '*.dll' -File)
                    foreach ($file in $runtimeFiles) {
                        if ($normalFiles.Name -notcontains $file.Name) {
                            $temporaryFile = Join-Path $applicationRoot $file.Name
                            if (Test-Path -LiteralPath $temporaryFile -PathType Leaf) {
                                Remove-Item -LiteralPath $temporaryFile -Force
                            }
                        }
                    }
                    $normalFiles | Copy-Item -Destination $applicationRoot -Force
                    Copy-Item -LiteralPath $normalManifest -Destination $applicationRoot -Force
                    Copy-Item -LiteralPath $normalSidecar -Destination (Join-Path $applicationRoot 'tagger_local_backend.exe') -Force
                    $normalWorker = Join-Path $tauriRoot 'binaries/tagger_inference_worker-x86_64-pc-windows-msvc.exe'
                    if (Test-Path -LiteralPath $normalWorker -PathType Leaf) {
                        Copy-Item -LiteralPath $normalWorker -Destination (Join-Path $applicationRoot 'tagger_inference_worker.exe') -Force
                    }
                }
            }
        }
        } catch {
            # A failed build already has a primary diagnostic. Do not hide it
            # behind cleanup; retain the isolated files for manual recovery.
            if ($buildCompleted) { $cleanupException = $_.Exception }
            else { Write-Warning "Could not fully restore Cargo output DLLs; backup retained at $isolatedDllRoot. $($_.Exception.Message)" }
        }
        Pop-Location
        if ($cleanupException) { throw $cleanupException }
    }
} finally {
    $buildLock.Dispose()
}
