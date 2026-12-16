#requires -Version 7.0
<#
.SYNOPSIS
Build, test and stage the Windows x64 C++ backend for the Tauri desktop client.
.DESCRIPTION
Uses installed tools first. Imports VS, probes C/C++ with Ninja, configures
vcpkg, builds Release /MT, runs targeted tests and a Unicode-path smoke, then
stages the sidecar and ORT. Does not build the Rust/frontend client.
Logs are in <build>/alice-build-logs. See docs/build-windows.md.
.PARAMETER Fresh
Pass --fresh to CMake: regenerate metadata, retaining vcpkg_installed.
No build directory or dependency root is recursively deleted by this script.
.PARAMETER ConfigureOnly
Stop after toolchain probing and project configuration; do not build or stage.
.PARAMETER CMakePath
Optional cmake.exe override. Otherwise use PATH, then Visual Studio's copy.
.PARAMETER NinjaPath
Optional ninja.exe override. Otherwise use PATH, then Visual Studio's copy.
.PARAMETER VisualStudioRoot
Optional VS installation override. Otherwise vswhere selects the latest C++ installation.
.PARAMETER Parallel
Optional build job count. Zero leaves concurrency to the build tool.
.PARAMETER SampleJpeg
Optional known YUV420 JPEG for the source-pixel-format integration check.
.EXAMPLE
./scripts/build_windows_host.ps1 -VcpkgRoot C:/deps/vcpkg -OnnxRuntimeRoot C:/deps/onnxruntime-cuda
#>
[CmdletBinding()]
param(
    [string]$VcpkgRoot = "",
    [string]$OnnxRuntimeRoot = "",
    [string]$BuildDirectory = "",
    [string]$SampleJpeg = "",
    [ValidateRange(0, 1024)][int]$Parallel = 0,
    [string]$CMakePath = "",
    [string]$NinjaPath = "",
    [string]$VisualStudioRoot = "",
    [switch]$Fresh,
    [switch]$ConfigureOnly
)

$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $false
if (-not $IsWindows) { throw 'Run this script in PowerShell 7 on Windows.' }
$repositoryRoot = Split-Path -Parent $PSScriptRoot

function Get-FullPath([string]$Value) {
    return $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Value)
}
function Require-File([string]$Path) {
    if (-not (Test-Path -LiteralPath $Path -PathType Leaf)) { throw "Required file is unavailable: $Path" }
}
function Find-Tool([string]$Explicit, [string]$Name, [string]$Fallback) {
    if ($Explicit) { $path = Get-FullPath $Explicit; Require-File $path; return $path }
    $command = Get-Command $Name -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($command) { return $command.Source }
    Require-File $Fallback
    return $Fallback
}
function CMake-Path([string]$Path) { return $Path.Replace('\', '/') }
function Same-Path([string]$Left, [string]$Right) {
    $leftPath = Get-FullPath $Left
    $rightPath = Get-FullPath $Right
    # CMake can save executable paths using Windows 8.3 names. Get-Item expands
    # those names, so an unchanged Ninja is not mistaken for a toolchain switch.
    if (Test-Path -LiteralPath $leftPath) { $leftPath = (Get-Item -LiteralPath $leftPath).FullName }
    if (Test-Path -LiteralPath $rightPath) { $rightPath = (Get-Item -LiteralPath $rightPath).FullName }
    return [string]::Equals($leftPath.TrimEnd('\', '/'),
        $rightPath.TrimEnd('\', '/'), [StringComparison]::OrdinalIgnoreCase)
}

# Resolve tools before VsDevCmd prepends its bundled CMake to PATH.
if (-not $VisualStudioRoot) {
    $vswhere = Join-Path ([Environment]::GetFolderPath('ProgramFilesX86')) 'Microsoft Visual Studio/Installer/vswhere.exe'
    Require-File $vswhere
    $vsPaths = @(& $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath)
    if ($LASTEXITCODE -ne 0 -or -not $vsPaths.Count) { throw 'Visual Studio with the Desktop C++ workload was not found.' }
    $VisualStudioRoot = ([string]$vsPaths[0]).Trim()
}
$VisualStudioRoot = Get-FullPath $VisualStudioRoot
$vsDevCmd = Join-Path $VisualStudioRoot 'Common7/Tools/VsDevCmd.bat'
Require-File $vsDevCmd
$vsCMakeRoot = Join-Path $VisualStudioRoot 'Common7/IDE/CommonExtensions/Microsoft/CMake'
$cmake = Find-Tool $CMakePath 'cmake.exe' (Join-Path $vsCMakeRoot 'CMake/bin/cmake.exe')
$ctest = Join-Path (Split-Path -Parent $cmake) 'ctest.exe'
Require-File $ctest
$ninja = Find-Tool $NinjaPath 'ninja.exe' (Join-Path $vsCMakeRoot 'Ninja/ninja.exe')
if (-not $VcpkgRoot) { $VcpkgRoot = $env:VCPKG_ROOT }
if (-not $VcpkgRoot) {
    $command = Get-Command vcpkg.exe -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($command) { $VcpkgRoot = Split-Path -Parent $command.Source }
}
if (-not $VcpkgRoot) {
    $vsVcpkg = Join-Path $VisualStudioRoot 'VC/vcpkg'
    if (Test-Path -LiteralPath (Join-Path $vsVcpkg 'vcpkg.exe')) { $VcpkgRoot = $vsVcpkg }
}
if (-not $VcpkgRoot) { throw 'vcpkg not found. Set VCPKG_ROOT or pass -VcpkgRoot.' }
$VcpkgRoot = Get-FullPath $VcpkgRoot
$vcpkg = Join-Path $VcpkgRoot 'vcpkg.exe'
$toolchain = Join-Path $VcpkgRoot 'scripts/buildsystems/vcpkg.cmake'
Require-File $vcpkg
Require-File $toolchain
if (-not $OnnxRuntimeRoot) { $OnnxRuntimeRoot = $env:ONNXRUNTIME_ROOT_DIR }
if (-not $OnnxRuntimeRoot) { $OnnxRuntimeRoot = $env:ORT_ROOT }
if (-not $OnnxRuntimeRoot) { $OnnxRuntimeRoot = Join-Path $repositoryRoot '.ci/onnxruntime-windows' }
$OnnxRuntimeRoot = Get-FullPath $OnnxRuntimeRoot
foreach ($file in @('include/onnxruntime_cxx_api.h', 'lib/onnxruntime.lib', 'lib/onnxruntime.dll')) {
    Require-File (Join-Path $OnnxRuntimeRoot $file)
}
$hasWindowsMl = (Test-Path -LiteralPath (Join-Path $OnnxRuntimeRoot 'include/WinMLEpCatalog.h') -PathType Leaf) -and
                (Test-Path -LiteralPath (Join-Path $OnnxRuntimeRoot 'lib/Microsoft.Windows.AI.MachineLearning.lib') -PathType Leaf) -and
                (Test-Path -LiteralPath (Join-Path $OnnxRuntimeRoot 'lib/Microsoft.Windows.AI.MachineLearning.dll') -PathType Leaf)
$hasLegacyShared = Test-Path -LiteralPath (Join-Path $OnnxRuntimeRoot 'lib/onnxruntime_providers_shared.dll') -PathType Leaf
if (-not $hasWindowsMl -and -not $hasLegacyShared) {
    throw "ONNX Runtime root must contain either Windows ML (WinMLEpCatalog.h + Microsoft.Windows.AI.MachineLearning.lib/.dll) or legacy onnxruntime_providers_shared.dll: $OnnxRuntimeRoot"
}
if ($SampleJpeg) { $SampleJpeg = Get-FullPath $SampleJpeg; Require-File $SampleJpeg }
if (-not $BuildDirectory) { $BuildDirectory = Join-Path $repositoryRoot 'build-windows-host-clean' }
$BuildDirectory = Get-FullPath $BuildDirectory
foreach ($protected in @($repositoryRoot, $VcpkgRoot, $OnnxRuntimeRoot)) {
    if ((Same-Path $BuildDirectory $protected) -or $protected.StartsWith($BuildDirectory.TrimEnd('\', '/') + '\', [StringComparison]::OrdinalIgnoreCase)) {
        throw "BuildDirectory must not be the source/dependency root or its ancestor: $BuildDirectory"
    }
}
New-Item -ItemType Directory -Force -Path $BuildDirectory | Out-Null
$buildLock = $null
$savedEnvironment = [Environment]::GetEnvironmentVariables('Process')
$logRoot = $null
try {
    try {
        $buildLock = [IO.File]::Open((Join-Path $BuildDirectory '.alice-build.lock'), [IO.FileMode]::OpenOrCreate, [IO.FileAccess]::ReadWrite, [IO.FileShare]::None)
    } catch { throw "Another ALICE build owns this directory, or it is not writable: $BuildDirectory. $($_.Exception.Message)" }
    $logRoot = Join-Path $BuildDirectory ('alice-build-logs/' + (Get-Date -Format 'yyyyMMdd-HHmmss-fff'))
    New-Item -ItemType Directory -Force -Path $logRoot | Out-Null
    function Invoke-Logged([string]$Name, [string]$Program, [string[]]$Arguments) {
        $log = Join-Path $logRoot "$Name.log"
        # JSON is diagnostic data describing argument boundaries, never shell input.
        @{ executable = $Program; arguments = $Arguments } | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath (Join-Path $logRoot "$Name-command.json") -Encoding utf8
        Write-Host "[$Name] $Program"
        & $Program @Arguments 2>&1 | Tee-Object -FilePath $log | Out-Host
        if ($LASTEXITCODE -ne 0) { throw "$Name failed with exit code $LASTEXITCODE. Log: $log" }
    }
    $cmakeVersion = @(& $cmake --version)
    if ($LASTEXITCODE -ne 0 -or ($cmakeVersion[0] -notmatch 'cmake version (\d+\.\d+\.\d+)') -or [version]$Matches[1] -lt [version]'3.24.0') {
        throw 'CMake 3.24+ is required. Select a working installation with -CMakePath.'
    }
    $ninjaVersion = & $ninja --version
    if ($LASTEXITCODE -ne 0) { throw "Ninja is not runnable: $ninja" }
    # Only the vendor .bat goes through cmd; all build tools receive native arrays.
    if ($vsDevCmd -match '["%\r\n]') { throw "Unsupported characters in VS installation path: $vsDevCmd" }
    $startInfo = [Diagnostics.ProcessStartInfo]::new()
    $startInfo.FileName = Join-Path ([Environment]::GetFolderPath('System')) 'cmd.exe'
    $startInfo.UseShellExecute = $false
    $startInfo.CreateNoWindow = $true
    $startInfo.RedirectStandardOutput = $true
    $startInfo.RedirectStandardError = $true
    $startInfo.StandardOutputEncoding = [Text.Encoding]::Unicode
    $startInfo.StandardErrorEncoding = [Text.Encoding]::Unicode
    # cmd uses its own quoting, not the CommandLineToArgvW escaping applied by
    # ArgumentList. The validated vendor path is the only substituted value.
    $startInfo.Arguments = '/d /u /v:off /s /c ""' + $vsDevCmd + '" -no_logo -arch=x64 -host_arch=x64 >nul && set"'
    $environmentProcess = [Diagnostics.Process]::Start($startInfo)
    $errorTask = $environmentProcess.StandardError.ReadToEndAsync()
    $environmentText = $environmentProcess.StandardOutput.ReadToEnd()
    $environmentProcess.WaitForExit()
    $environmentError = $errorTask.GetAwaiter().GetResult()
    $environmentExit = $environmentProcess.ExitCode
    $environmentProcess.Dispose()
    if ($environmentExit -ne 0) { throw "VsDevCmd failed ($environmentExit): $environmentError" }
    foreach ($line in $environmentText -split '\r?\n') {
        if ($line -match '^([^=]+)=(.*)$') { [Environment]::SetEnvironmentVariable($Matches[1], $Matches[2], 'Process') }
    }
    $env:PATH = (Split-Path -Parent $cmake) + ';' + (Split-Path -Parent $ninja) + ';' + $env:PATH
    $env:VCPKG_ROOT = $VcpkgRoot
    $env:VCPKG_VISUAL_STUDIO_PATH = $VisualStudioRoot
    $compiler = (Get-Command cl.exe -CommandType Application -ErrorAction Stop).Source
    $hasCuda = Test-Path -LiteralPath (Join-Path $OnnxRuntimeRoot 'lib/onnxruntime_providers_cuda.dll')
    $hasWindowsMlRuntime = Test-Path -LiteralPath (Join-Path $OnnxRuntimeRoot 'lib/Microsoft.Windows.AI.MachineLearning.dll')
    [ordered]@{
        powershell = $PSVersionTable.PSVersion.ToString(); source = $repositoryRoot; build = $BuildDirectory
        visualStudio = $VisualStudioRoot; compiler = $compiler; cmake = $cmake; cmakeVersion = $cmakeVersion[0]
        ninja = $ninja; ninjaVersion = "$ninjaVersion"; vcpkg = $VcpkgRoot
        onnxRuntime = $OnnxRuntimeRoot; windowsMlPresent = $hasWindowsMlRuntime; cudaProviderPresent = $hasCuda; fresh = [bool]$Fresh
    } | ConvertTo-Json | Tee-Object -FilePath (Join-Path $logRoot 'tools.json') | Out-Host
    Invoke-Logged 'vcpkg-version' $vcpkg @('version')
    if (-not $hasWindowsMlRuntime -and -not $hasCuda) { Write-Warning 'Selected CPU-only ONNX Runtime; hardware acceleration will not be available.' }
    $cachePath = Join-Path $BuildDirectory 'CMakeCache.txt'
    if (Test-Path -LiteralPath $cachePath) {
        Copy-Item -LiteralPath $cachePath -Destination (Join-Path $logRoot 'CMakeCache-before.txt')
        $cache = @{}
        foreach ($line in Get-Content -LiteralPath $cachePath) {
            if ($line -match '^([^/#][^:]*):[^=]*=(.*)$') { $cache[$Matches[1]] = $Matches[2] }
        }
        if ($cache.CMAKE_HOME_DIRECTORY -and -not (Same-Path $cache.CMAKE_HOME_DIRECTORY $repositoryRoot)) { throw 'CMake cache belongs to another source directory. Choose a different -BuildDirectory.' }
        $incompatible = @()
        $expected = @{ CMAKE_GENERATOR='Ninja'; VCPKG_TARGET_TRIPLET='x64-windows-alice'; VCPKG_HOST_TRIPLET='x64-windows-static'; CMAKE_MSVC_RUNTIME_LIBRARY='MultiThreaded'; CMAKE_BUILD_TYPE='Release' }
        foreach ($key in $expected.Keys) {
            if ($cache[$key] -and $cache[$key] -ne $expected[$key]) { $incompatible += $key }
        }
        foreach ($pair in @(@('CMAKE_MAKE_PROGRAM', $ninja), @('CMAKE_TOOLCHAIN_FILE', $toolchain), @('CMAKE_C_COMPILER', $compiler), @('CMAKE_CXX_COMPILER', $compiler), @('CMAKE_COMMAND', $cmake))) {
            if ($cache[$pair[0]] -and -not (Same-Path $cache[$pair[0]] $pair[1])) { $incompatible += $pair[0] }
        }
        if ($incompatible.Count -and -not $Fresh) { throw "Cached toolchain differs ($($incompatible -join ', ')). Re-run with -Fresh to regenerate CMake metadata while retaining vcpkg_installed." }
    }
    # A new dependency-free probe separates VS/SDK/CMake/Ninja from project failures.
    $probeSource = Join-Path $logRoot 'probe-source'
    $probeBuild = Join-Path $logRoot 'probe-build'
    New-Item -ItemType Directory -Path $probeSource | Out-Null
    Set-Content -LiteralPath (Join-Path $probeSource 'CMakeLists.txt') -Encoding utf8 -Value @'
cmake_minimum_required(VERSION 3.24)
project(ALICEWindowsToolchainProbe LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
add_executable(alice_toolchain_probe probe.cpp)
'@
    Set-Content -LiteralPath (Join-Path $probeSource 'probe.cpp') -Encoding utf8 -Value '#include <span>
int main() { int value = 0; return std::span<int>(&value, 1).front(); }'
    Invoke-Logged 'probe-configure' $cmake @('--debug-trycompile', '-S', $probeSource, '-B', $probeBuild, '-G', 'Ninja', "-DCMAKE_MAKE_PROGRAM:FILEPATH=$(CMake-Path $ninja)", "-DCMAKE_C_COMPILER:FILEPATH=$(CMake-Path $compiler)", "-DCMAKE_CXX_COMPILER:FILEPATH=$(CMake-Path $compiler)", '-DCMAKE_TOOLCHAIN_FILE:FILEPATH=', '-DCMAKE_BUILD_TYPE=Release', '-DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded')
    Invoke-Logged 'probe-build' $cmake @('--build', $probeBuild)
    $configureArguments = @('--debug-trycompile', '-S', $repositoryRoot, '-B', $BuildDirectory, '-G', 'Ninja',
        "-DCMAKE_MAKE_PROGRAM:FILEPATH=$(CMake-Path $ninja)", "-DCMAKE_C_COMPILER:FILEPATH=$(CMake-Path $compiler)", "-DCMAKE_CXX_COMPILER:FILEPATH=$(CMake-Path $compiler)", '-DCMAKE_BUILD_TYPE=Release', '-DCMAKE_EXPORT_COMPILE_COMMANDS=ON',
        '-DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded', '-DBUILD_TESTING=ON', '-DTAGGER_ENABLE_STANDALONE_TENSORRT=OFF',
        "-DCMAKE_TOOLCHAIN_FILE:FILEPATH=$(CMake-Path $toolchain)", '-DVCPKG_TARGET_TRIPLET=x64-windows-alice', '-DVCPKG_HOST_TRIPLET=x64-windows-static',
        "-DONNXRUNTIME_ROOT_DIR:PATH=$(CMake-Path $OnnxRuntimeRoot)",
        "-DONNXRUNTIME_INCLUDE_DIRS:PATH=$(CMake-Path (Join-Path $OnnxRuntimeRoot 'include'))",
        "-DONNXRUNTIME_LIB_DIR:PATH=$(CMake-Path (Join-Path $OnnxRuntimeRoot 'lib'))",
        "-DONNXRUNTIME_LIBRARY:FILEPATH=$(CMake-Path (Join-Path $OnnxRuntimeRoot 'lib/onnxruntime.lib'))")
    if ($Fresh) { $configureArguments = @('--fresh') + $configureArguments }
    Invoke-Logged 'configure' $cmake $configureArguments
    if ($ConfigureOnly) { Write-Host "Configuration passed. Logs: $logRoot"; return }
    $targets = @('tagger_image_decoder_tests', 'tagger_source_pixel_format_tests', 'tagger_local_service_tests', 'tagger_catalog_database_tests',
        'tagger_model_install_tests', 'tagger_model_install_worker_tests', 'tagger_inference_worker_supervisor_tests',
        'tagger_local_backend', 'tagger_inference_worker')
    $buildArguments = @('--build', $BuildDirectory, '--target') + $targets
    if ($Parallel -gt 0) { $buildArguments += @('--parallel', "$Parallel") }
    Invoke-Logged 'build' $cmake $buildArguments
    Invoke-Logged 'ctest' $ctest @('--test-dir', $BuildDirectory, '--output-on-failure', '--no-tests=error', '-R', '^tagger_(image_decoder|source_pixel_format|local_service|catalog_database|model_install|model_install_worker|inference_worker_supervisor)_unit$')
    if ($SampleJpeg) { Invoke-Logged 'sample-jpeg' (Join-Path $BuildDirectory 'tagger_source_pixel_format_tests.exe') @($SampleJpeg) }
    $commands = Get-Content -Raw -LiteralPath (Join-Path $BuildDirectory 'compile_commands.json') | ConvertFrom-Json
    $projectCommands = @($commands | Where-Object { (Get-FullPath $_.file).StartsWith($repositoryRoot.TrimEnd('\', '/') + '\', [StringComparison]::OrdinalIgnoreCase) })
    $badCommands = @($projectCommands | Where-Object { $_.command -match '(^|\s)[/-]MDd?(\s|$)' -or $_.command -notmatch '(^|\s)[/-]MT(\s|$)' })
    if (-not $projectCommands.Count -or $badCommands.Count) { throw 'MSVC /MT audit failed; inspect compile_commands.json.' }
    "MSVC /MT audit passed: $($projectCommands.Count) project commands." | Tee-Object -FilePath (Join-Path $logRoot 'runtime-audit.log') | Out-Host
    # Child PowerShell isolates helper environment changes and propagates errors.
    $pwsh = Join-Path $PSHOME 'pwsh.exe'
    Invoke-Logged 'sidecar-smoke' $pwsh @('-NoProfile', '-File', (Join-Path $PSScriptRoot 'test_windows_sidecar.ps1'), '-Sidecar', (Join-Path $BuildDirectory 'tagger_local_backend.exe'), '-OnnxRuntimeRoot', $OnnxRuntimeRoot)
    Invoke-Logged 'stage' $pwsh @('-NoProfile', '-File', (Join-Path $PSScriptRoot 'stage_windows_desktop_bundle.ps1'), '-BuildDirectory', $BuildDirectory, '-OnnxRuntimeRoot', $OnnxRuntimeRoot)
    Write-Host "Windows C++ build, tests, /MT audit, smoke and staging passed. Logs: $logRoot"
    Write-Host 'Next: build/run the desktop client using docs/build-windows.md.'
} catch {
    if ($logRoot) {
        $_ | Out-String | Set-Content -LiteralPath (Join-Path $logRoot 'failure.txt') -Encoding utf8
        foreach ($relative in @('CMakeCache.txt', 'CMakeFiles/CMakeConfigureLog.yaml', 'vcpkg-manifest-install.log')) {
            $source = Join-Path $BuildDirectory $relative
            if (Test-Path -LiteralPath $source -PathType Leaf) { Copy-Item -LiteralPath $source -Destination (Join-Path $logRoot ([IO.Path]::GetFileName($relative))) }
        }
        Write-Warning "Build stopped. Diagnostics: $logRoot. Failed try_compile trees were retained; no automatic cleanup or generator switch was performed."
    }
    throw
} finally {
    $originalNames = [Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
    foreach ($name in $savedEnvironment.Keys) { [void]$originalNames.Add([string]$name) }
    foreach ($name in @([Environment]::GetEnvironmentVariables('Process').Keys)) {
        if (-not $originalNames.Contains([string]$name)) { Remove-Item -LiteralPath "Env:$name" -ErrorAction SilentlyContinue }
    }
    foreach ($name in $savedEnvironment.Keys) { [Environment]::SetEnvironmentVariable([string]$name, [string]$savedEnvironment[$name], 'Process') }
    if ($buildLock) { $buildLock.Dispose() }
}
