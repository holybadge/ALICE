#requires -Version 7.0
# Compile an inert installer with the production hook and no payload or registry writes.
[CmdletBinding()]
param([string]$MakeNsis = "$env:LOCALAPPDATA/tauri/NSIS/makensis.exe")
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$hook = Join-Path $root 'apps/desktop/src-tauri/windows/component-terms.nsh'
$work = New-Item -ItemType Directory -Path (Join-Path ([IO.Path]::GetTempPath()) ([guid]::NewGuid().ToString('N')))
try {
    $script = Join-Path $work 'probe.nsi'
    $exe = Join-Path $work 'probe.exe'
    @'
Unicode true
RequestExecutionLevel user
Name "ALICE terms test"
OutFile "probe.exe"
!include MUI2.nsh
!include FileFunc.nsh
!include "component-terms.nsh"
!insertmacro MUI_PAGE_LICENSE "terms.txt"
!insertmacro MUI_PAGE_INSTFILES
!insertmacro MUI_LANGUAGE "English"
Section
  SetErrorLevel 99
  Quit
SectionEnd
'@ | Set-Content -LiteralPath $script -Encoding utf8BOM
    Copy-Item -LiteralPath $hook -Destination $work
    Set-Content -LiteralPath (Join-Path $work 'terms.txt') -Value 'Test only.' -Encoding utf8BOM
    & $MakeNsis /V2 $script
    if ($LASTEXITCODE) { throw 'NSIS probe compilation failed.' }
    foreach ($mode in '/S', '/P', '/UPDATE /S', '/UPDATE /P') {
        $process = Start-Process -FilePath $exe -ArgumentList $mode -PassThru
        if (-not $process.WaitForExit(10000)) {
            $process.Kill()
            throw "Probe timed out in mode $mode"
        }
        if ($process.ExitCode -ne 1639) { throw "Unexpected exit code in mode $mode - $($process.ExitCode)" }
    }
    Write-Host 'NSIS terms hook rejected all four unattended modes.'
} finally {
    Remove-Item -LiteralPath $work -Recurse -Force
}
