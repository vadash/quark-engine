@echo off
setlocal
if not defined RUNNER_TEMP exit /b 1
set "status=%RUNNER_TEMP%\quark-build.status"
>"%status%" echo building
if errorlevel 1 exit /b 1
cd /d "%~dp0.." || exit /b 1
call "%VS_INSTALL_DIR%\Common7\Tools\VsDevCmd.bat" -arch=x64 -host_arch=x64 || exit /b 1
"%MSBUILD_EXE%" "src\QUARK ENGINE.sln" /t:Build /p:Configuration=DX11-AVX /p:Platform=x64 /p:PlatformToolset=v145 /m:4 /p:CL_MPCount=4 /nologo /v:minimal
if not "%ERRORLEVEL%"=="0" exit /b 1
>"%status%" echo success
