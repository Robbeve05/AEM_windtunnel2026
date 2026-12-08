@echo off
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat" >nul
cd /d "C:\Software\AEM_windtunnel2026\output\V20_Diagnostics\test-output"
cl /nologo /W4 /WX /std:c11 /I"C:\Software\AEM_windtunnel2026\output\V20_Diagnostics\include" "C:\Software\AEM_windtunnel2026\output\V20_Diagnostics\tests\test_bench.c" "C:\Software\AEM_windtunnel2026\output\V20_Diagnostics\src\bench_core.c" /Fe:test_bench.exe
if errorlevel 1 exit /b 1
test_bench.exe
if errorlevel 1 exit /b 1
cl /nologo /W4 /WX /std:c11 /I"C:\Software\AEM_windtunnel2026\output\V20_Diagnostics\components\mbdiag" "C:\Software\AEM_windtunnel2026\output\V20_Diagnostics\tests\test_mbdiag.c" "C:\Software\AEM_windtunnel2026\output\V20_Diagnostics\components\mbdiag\mbdiag_core.c" /Fe:test_mbdiag.exe
if errorlevel 1 exit /b 1
test_mbdiag.exe
exit /b %errorlevel%
