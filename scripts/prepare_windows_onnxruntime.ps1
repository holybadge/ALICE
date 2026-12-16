[CmdletBinding()]
param(
    [string]$OutputRoot = "",
    [switch]$UseLegacyCpuOrt,
    [switch]$EnableCuda,
    [string]$CudaRuntimeRoot = ""
)

$ErrorActionPreference = "Stop"
if ($UseLegacyCpuOrt -and $EnableCuda) {
    throw "Cannot combine -UseLegacyCpuOrt with -EnableCuda."
}

$repositoryRoot = Split-Path -Parent $PSScriptRoot
if (-not $OutputRoot) {
    $OutputRoot = Join-Path $repositoryRoot ".ci/onnxruntime-windows"
}
$OutputRoot = [System.IO.Path]::GetFullPath($OutputRoot)

$mode = if ($EnableCuda) {
    "cuda"
} elseif ($UseLegacyCpuOrt) {
    "legacy-cpu"
} else {
    "windows-ml"
}

if ($mode -eq "windows-ml") {
    $packageId = "microsoft.windows.ai.machinelearning"
    $version = "2.6.93"
    $expectedSha256 = "219bd7862a617f63f95e598c1c7e3b7c21c1e0fa28bf54ff9e6484d72ff6eba6"
} elseif ($mode -eq "cuda") {
    $packageId = "microsoft.ml.onnxruntime.gpu.windows"
    $version = "1.22.0"
    $expectedSha256 = "5496c77ed4ea1835caf27fe2f1cc3e52f68fc4a29c3dd84125b8e15c0e444daa"
} else {
    $packageId = "microsoft.ml.onnxruntime"
    $version = "1.22.0"
    $expectedSha256 = "d571e63a2329baacb713f441e65ad75284de354db6e1ac435fe4bebbb417986a"
}

$packageName = "$packageId.$version.nupkg"
$url = "https://api.nuget.org/v3-flatcontainer/$packageId/$version/$packageName"
$temporaryRoot = Join-Path ([System.IO.Path]::GetTempPath()) ("alice-ort-" + [guid]::NewGuid())
$package = Join-Path $temporaryRoot $packageName
$expanded = Join-Path $temporaryRoot "expanded"

try {
    New-Item -ItemType Directory -Force -Path $temporaryRoot | Out-Null
    Write-Host "Downloading $packageId $version..."
    Invoke-WebRequest -Uri $url -OutFile $package
    $actualSha256 = (Get-FileHash -Algorithm SHA256 $package).Hash.ToLowerInvariant()
    if ($actualSha256 -ne $expectedSha256) {
        throw "Package SHA-256 mismatch for ${packageName}: $actualSha256 (expected $expectedSha256)"
    }
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    [System.IO.Compression.ZipFile]::ExtractToDirectory($package, $expanded)

    $includeOut = Join-Path $OutputRoot "include"
    $libOut = Join-Path $OutputRoot "lib"
    New-Item -ItemType Directory -Force -Path $includeOut, $libOut | Out-Null

    # Clean only runtime files owned by this preparer; never delete arbitrary caller files.
    Get-ChildItem -LiteralPath $libOut -File -ErrorAction SilentlyContinue |
        Where-Object {
            ($_.Name -like 'onnxruntime*' -or
             $_.Name -like 'Microsoft.Windows.AI.MachineLearning*' -or
             $_.Name -ieq 'DirectML.dll') -and
            $_.Extension -in '.dll', '.lib'
        } |
        Remove-Item -Force
    foreach ($header in @('WinMLEpCatalog.h', 'WinMLAsync.h', 'WinMLModelCatalog.h')) {
        $existingHeader = Join-Path $includeOut $header
        if (Test-Path -LiteralPath $existingHeader -PathType Leaf) {
            Remove-Item -LiteralPath $existingHeader -Force
        }
    }

    if ($mode -eq "windows-ml") {
        # Copy WinML C API headers and ONNX Runtime headers into include/.
        Copy-Item -Force (Join-Path $expanded "include/*.h") $includeOut
        Copy-Item -Force (Join-Path $expanded "include/winml/*.h") $includeOut
        $winmlIncludeOut = Join-Path $includeOut "winml"
        New-Item -ItemType Directory -Force -Path $winmlIncludeOut | Out-Null
        Copy-Item -Force (Join-Path $expanded "include/winml/*.h") $winmlIncludeOut

        Copy-Item -Force (Join-Path $expanded "lib/native/x64/onnxruntime.lib") `
            (Join-Path $libOut "onnxruntime.lib")
        Copy-Item -Force (Join-Path $expanded "lib/native/x64/Microsoft.Windows.AI.MachineLearning.lib") `
            (Join-Path $libOut "Microsoft.Windows.AI.MachineLearning.lib")
        Copy-Item -Force (Join-Path $expanded "runtimes/win-x64/native/onnxruntime.dll") `
            (Join-Path $libOut "onnxruntime.dll")
        Copy-Item -Force (Join-Path $expanded "runtimes/win-x64/native/Microsoft.Windows.AI.MachineLearning.dll") `
            (Join-Path $libOut "Microsoft.Windows.AI.MachineLearning.dll")
        Copy-Item -Force (Join-Path $expanded "runtimes/win-x64/native/DirectML.dll") `
            (Join-Path $libOut "DirectML.dll")

        $licensesOut = Join-Path $OutputRoot "licenses"
        New-Item -ItemType Directory -Force -Path $licensesOut | Out-Null
        foreach ($notice in @("license.txt", "ThirdPartyNotices.txt")) {
            $sourceNotice = Join-Path $expanded $notice
            if (Test-Path -LiteralPath $sourceNotice -PathType Leaf) {
                Copy-Item -Force $sourceNotice (Join-Path $licensesOut $notice)
            }
        }
        [ordered]@{
            packageId = "Microsoft.Windows.AI.MachineLearning"
            version = $version
            sha256 = $actualSha256
            includesDirectMl = $true
        } | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $OutputRoot "windows-ml-package.json") -Encoding utf8NoBOM

        Write-Host "Prepared Windows ML ($packageId $version + DirectML fallback) at $OutputRoot"
    } else {
        $includeSource = if ($EnableCuda) {
            Join-Path $expanded "buildTransitive/native/include/*"
        } else {
            Join-Path $expanded "build/native/include/*"
        }
        Copy-Item -Recurse -Force $includeSource $includeOut
        Copy-Item -Force (Join-Path $expanded "runtimes/win-x64/native/onnxruntime.lib") `
            (Join-Path $libOut "onnxruntime.lib")
        Copy-Item -Force (Join-Path $expanded "runtimes/win-x64/native/onnxruntime.dll") `
            (Join-Path $libOut "onnxruntime.dll")
        Copy-Item -Force `
            (Join-Path $expanded "runtimes/win-x64/native/onnxruntime_providers_shared.dll") `
            (Join-Path $libOut "onnxruntime_providers_shared.dll")
        if ($EnableCuda) {
            Copy-Item -Force `
                (Join-Path $expanded "runtimes/win-x64/native/onnxruntime_providers_cuda.dll") `
                (Join-Path $libOut "onnxruntime_providers_cuda.dll")
            if ($CudaRuntimeRoot) {
                if (-not (Test-Path -LiteralPath $CudaRuntimeRoot -PathType Container)) {
                    throw "CUDA runtime directory is unavailable: $CudaRuntimeRoot"
                }
                Get-ChildItem -LiteralPath $CudaRuntimeRoot -Filter '*.dll' -File -Recurse |
                    Copy-Item -Destination $libOut -Force
            }
            Write-Host "CUDA provider enabled. CUDA 12.x and cuDNN 9 runtime DLLs must be adjacent to ORT or on PATH."
        }
        Write-Host "Prepared ONNX Runtime $version ($mode) at $OutputRoot"
    }
} finally {
    Remove-Item -Recurse -Force -ErrorAction SilentlyContinue $temporaryRoot
}
