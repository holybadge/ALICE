#requires -Version 7.0
[CmdletBinding(DefaultParameterSetName = 'Root')]
param(
    [Parameter(Mandatory = $true)]
    [string]$Sidecar,
    [Parameter(Mandatory = $true, ParameterSetName = 'Root')]
    [string]$OnnxRuntimeRoot,
    [Parameter(Mandatory = $true, ParameterSetName = 'Directory')]
    [string]$RuntimeDirectory,
    [ValidateRange(1, 300)][int]$TimeoutSeconds = 30,
    [string[]]$RequireBackend = @()
)

$ErrorActionPreference = "Stop"
if (-not $IsWindows) { throw 'Run this script in PowerShell 7 on Windows.' }
$Sidecar = [System.IO.Path]::GetFullPath($Sidecar)
if (-not (Test-Path -LiteralPath $Sidecar -PathType Leaf)) {
    throw "Windows sidecar is unavailable: $Sidecar"
}
$runtimeLib = if ($RuntimeDirectory) {
    [System.IO.Path]::GetFullPath($RuntimeDirectory)
} else {
    Join-Path ([System.IO.Path]::GetFullPath($OnnxRuntimeRoot)) "lib"
}
$onnxRuntimeFile = Join-Path $runtimeLib "onnxruntime.dll"
if (-not (Test-Path -LiteralPath $onnxRuntimeFile -PathType Leaf)) {
    throw "Required Windows runtime is unavailable: $onnxRuntimeFile"
}
$hasWindowsMl = Test-Path -LiteralPath (Join-Path $runtimeLib "Microsoft.Windows.AI.MachineLearning.dll") -PathType Leaf
$hasLegacyShared = Test-Path -LiteralPath (Join-Path $runtimeLib "onnxruntime_providers_shared.dll") -PathType Leaf
if (-not $hasWindowsMl -and -not $hasLegacyShared) {
    throw "Required Windows runtime provider DLL is unavailable (expected Microsoft.Windows.AI.MachineLearning.dll or onnxruntime_providers_shared.dll) in $runtimeLib"
}
$runtimeFiles = @(Get-ChildItem -LiteralPath $runtimeLib -Filter '*.dll' -File |
    Select-Object -ExpandProperty FullName)
if (-not $RuntimeDirectory) {
    # Before staging, FFmpeg sits beside the backend, outside the ORT SDK.
    foreach ($name in Get-Content -LiteralPath (Join-Path $PSScriptRoot 'windows-ffmpeg-dlls.txt')) {
        $runtimeFiles += Join-Path (Split-Path -Parent (Resolve-Path -LiteralPath $Sidecar)) $name
    }
}
$unicodeName = "ALICE-" + [char]0x56FE + [char]0x5E93 + "-caf" + `
    [char]0x00E9 + "-" + [char]::ConvertFromUtf32(0x1F4C1) + "-" + [guid]::NewGuid()
$temporaryRoot = [System.IO.Path]::GetFullPath([System.IO.Path]::GetTempPath()).TrimEnd('\', '/')
$testRoot = [System.IO.Path]::GetFullPath((Join-Path $temporaryRoot $unicodeName))
$launchRoot = Join-Path $testRoot "launch"
$testSidecar = Join-Path $launchRoot ([System.IO.Path]::GetFileName($Sidecar))
$database = Join-Path $testRoot "catalog.sqlite3"
$modelRoot = Join-Path $testRoot "models"

try {
    New-Item -ItemType Directory -Force -Path $launchRoot, $modelRoot | Out-Null
    Copy-Item -Force -LiteralPath $Sidecar -Destination $testSidecar
    Copy-Item -Force -LiteralPath $runtimeFiles -Destination $launchRoot
    $request = '{"v":1,"id":"00000000-0001-7000-8000-000000000001","method":"health","params":{}}' + "`n"
    $startInfo = [Diagnostics.ProcessStartInfo]::new()
    $startInfo.FileName = $testSidecar
    $startInfo.WorkingDirectory = $launchRoot
    $startInfo.UseShellExecute = $false
    $startInfo.CreateNoWindow = $true
    $startInfo.RedirectStandardInput = $true
    $startInfo.RedirectStandardOutput = $true
    $startInfo.RedirectStandardError = $true
    $startInfo.StandardOutputEncoding = [Text.UTF8Encoding]::new($false)
    $startInfo.StandardErrorEncoding = [Text.UTF8Encoding]::new($false)
    $startInfo.Environment['TAGGER_MODEL_ROOT'] = $modelRoot
    $startInfo.Environment['APPDATA'] = $testRoot
    $startInfo.Environment['LOCALAPPDATA'] = $testRoot
    $startInfo.Environment['TEMP'] = $testRoot
    $startInfo.Environment['TMP'] = $testRoot
    # Only the copied closure and Windows system directories are available to
    # the child; developer CUDA/ORT PATH entries must not conceal missing DLLs.
    $startInfo.Environment['PATH'] = $launchRoot + ';' + [Environment]::GetFolderPath('System') + ';' + $env:SystemRoot
    [void]$startInfo.ArgumentList.Add('--stdio')
    [void]$startInfo.ArgumentList.Add('--database')
    [void]$startInfo.ArgumentList.Add($database)
    $process = [Diagnostics.Process]::new()
    $process.StartInfo = $startInfo
    if (-not $process.Start()) { throw 'Windows sidecar process could not be started' }
    try {
        $outputTask = $process.StandardOutput.ReadToEndAsync()
        $errorTask = $process.StandardError.ReadToEndAsync()
        $process.StandardInput.Write($request)
        $process.StandardInput.Close()
        if (-not $process.WaitForExit($TimeoutSeconds * 1000)) {
            try { $process.Kill($true) } catch { }
            [void]$process.WaitForExit(5000)
            throw "Windows sidecar health smoke timed out after $TimeoutSeconds seconds"
        }
        $output = $outputTask.GetAwaiter().GetResult()
        $errorOutput = $errorTask.GetAwaiter().GetResult()
        if ($process.ExitCode -ne 0) {
            throw "Windows sidecar exited with code $($process.ExitCode): $($errorOutput.Trim())"
        }
    } finally {
        if (-not $process.HasExited) {
            try { $process.Kill($true); [void]$process.WaitForExit(5000) } catch { }
        }
        $process.Dispose()
    }
    $response = $output -split '\r?\n' | Where-Object { $_.Trim() } | Select-Object -First 1 | ConvertFrom-Json
    if (-not $response.ok -or $response.result.status -ne "ok") {
        throw "Windows sidecar health smoke did not report ok"
    }
    $reportedBackends = @($response.result.inferenceBackends | Where-Object { $null -ne $_ })
    foreach ($backendId in $RequireBackend) {
        $backend = $reportedBackends | Where-Object { $_.id -ceq $backendId } | Select-Object -First 1
        if ($null -eq $backend) {
            throw "Windows sidecar health did not report required backend: $backendId"
        }
        if ($backend.available -isnot [bool] -or -not $backend.available) {
            $reason = if ($backend.reason) { ": $($backend.reason)" } else { '' }
            throw "Windows sidecar backend is unavailable: $backendId$reason"
        }
    }
    if ($reportedBackends.Count -gt 0) {
        $summary = ($reportedBackends | ForEach-Object {
            $availability = if ($_.available -is [bool] -and $_.available) { 'available' } else { 'unavailable' }
            "$($_.id)=$availability"
        }) -join ', '
        Write-Host "Reported inference backends: $summary"
    }
    if (-not (Test-Path -LiteralPath $database -PathType Leaf)) {
        throw "Windows sidecar did not create the Unicode-path catalog"
    }
    Write-Host "Windows Unicode argv/SQLite sidecar smoke passed."
} finally {
    # Delete only the generated direct child of the resolved temporary root.
    if ([System.IO.Path]::GetDirectoryName($testRoot) -ne $temporaryRoot -or
        [System.IO.Path]::GetFileName($testRoot) -ne $unicodeName) {
        throw "Refusing to clean an unexpected smoke directory: $testRoot"
    }
    if (Test-Path -LiteralPath $testRoot) {
        Remove-Item -LiteralPath $testRoot -Recurse -Force -ErrorAction SilentlyContinue
    }
}
