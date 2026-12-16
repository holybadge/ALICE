#requires -Version 7.0
# Only called for isolated Windows ML NSIS staging, never on an installation.
[CmdletBinding()]
param([Parameter(Mandatory)][string]$RunRoot)
$ErrorActionPreference = 'Stop'
$cache = Join-Path $PSScriptRoot '../.ci/windows-ml-nuget'
$packages = Join-Path $RunRoot 'nuget'
$lib = Join-Path $RunRoot 'payload/resources/windows/runtime/lib'
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
$msbuild = & $vswhere -latest -products '*' -requires Microsoft.Component.MSBuild -find 'MSBuild\Current\Bin\MSBuild.exe' | Select-Object -First 1
if (-not $msbuild) { throw 'MSBuild required for Windows App SDK self-contained staging.' }
New-Item -ItemType Directory -Force -Path $cache | Out-Null
New-Item -ItemType Directory -Path $packages | Out-Null

function Expand-PinnedNuget($Name, $Version, $Sha256, $Folder) {
    $id = $Name.ToLowerInvariant()
    $file = "$id.$Version.nupkg"
    $archive = Join-Path $cache $file
    if (-not (Test-Path -LiteralPath $archive)) {
        $download = Join-Path $packages $file
        Invoke-WebRequest -Uri "https://api.nuget.org/v3-flatcontainer/$id/$Version/$file" -OutFile $download
        if ((Get-FileHash $download).Hash -ne $Sha256) { throw "Unexpected download: $Name $Version" }
        Move-Item -LiteralPath $download -Destination $archive
    }
    if ((Get-FileHash $archive).Hash -ne $Sha256) { throw "Unexpected package: $archive" }
    [IO.Compression.ZipFile]::ExtractToDirectory($archive, (Join-Path $packages $Folder))
}
Expand-PinnedNuget Microsoft.WindowsAppSDK 2.6.5 07ea93b8d30e9fe1997956fba805dc2ca1441e0160175d2cbecb0566b6cd932e sdk
Expand-PinnedNuget Microsoft.WindowsAppSDK.Runtime 2.6.5 b18d0d0ecae0c62230dc70fcc30f843d3f3a49c806f861d2b1990b2f01ee6352 runtime
Expand-PinnedNuget Microsoft.WindowsAppSDK.ML 2.6.5 30389fdda2f03340bcd3a119521ca25267d4c917841b4dabcd841efde114f30d bridge
Expand-PinnedNuget Microsoft.Windows.AI.MachineLearning 2.6.93 219bd7862a617f63f95e598c1c7e3b7c21c1e0fa28bf54ff9e6484d72ff6eba6 ml

# Move the CMake SDK copies aside so MSBuild must actually populate the
# installer's payload. The existing manifest must still match exactly.
$names = @('DirectML.dll', 'onnxruntime.dll', 'Microsoft.Windows.AI.MachineLearning.dll')
foreach ($name in $names) { Move-Item -LiteralPath (Join-Path $lib $name) -Destination $packages }
& $msbuild (Join-Path $PSScriptRoot 'windows-ml.proj') -nologo -nr:false -v:minimal "-p:Packages=$packages" "-p:OutputPath=$lib\" "-p:BaseIntermediateOutputPath=$packages\obj\"
if ($LASTEXITCODE) { throw 'Windows App SDK deployment failed.' }
foreach ($name in $names) {
    if ((Get-FileHash (Join-Path $packages $name)).Hash -ne (Get-FileHash (Join-Path $lib $name)).Hash) {
        throw "Build SDK differs from deployed Windows App SDK: $name"
    }
}
Remove-Item -LiteralPath $packages -Recurse -Force
