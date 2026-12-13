$ErrorActionPreference='Stop'
# Tests live in archive/tests/output/V20_Diagnostics/tests; the diagnostic project stays in output/V20_Diagnostics.
$root=(Resolve-Path (Join-Path $PSScriptRoot '..\..\..\..\..\output\V20_Diagnostics')).Path
$vswhere=Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
$vs=& $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if(-not $vs){throw 'Visual Studio C++ Build Tools ontbreekt'}
$out=Join-Path $root 'test-output';New-Item -ItemType Directory -Force -Path $out|Out-Null
$vcvars=Join-Path $vs 'VC\Auxiliary\Build\vcvars64.bat'
$batch=Join-Path $out 'test.cmd'
@('@echo off',('call "'+$vcvars+'" >nul'),('cd /d "'+$out+'"'),('cl /nologo /W4 /WX /std:c11 /I"'+$root+'\include" "'+$PSScriptRoot+'\test_bench.c" "'+$root+'\src\bench_core.c" /Fe:test_bench.exe'),'if errorlevel 1 exit /b 1','test_bench.exe','if errorlevel 1 exit /b 1',('cl /nologo /W4 /WX /std:c11 /I"'+$root+'\components\mbdiag" "'+$PSScriptRoot+'\test_mbdiag.c" "'+$root+'\components\mbdiag\mbdiag_core.c" /Fe:test_mbdiag.exe'),'if errorlevel 1 exit /b 1','test_mbdiag.exe','exit /b %errorlevel%')|Set-Content -LiteralPath $batch -Encoding ascii
& cmd.exe /d /s /c ('call "'+$batch+'"')
if($LASTEXITCODE-ne 0){throw 'Tests mislukt'}
