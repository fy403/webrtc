@echo off
setlocal EnableDelayedExpansion
rem ============================================================================
rem  Windows 入口：自动检测 Git Bash / WSL，然后调用跨平台 install.sh
rem  用法：install.bat [deps|libdatachannel|build|video|audio|info|all]
rem ============================================================================

set "SCRIPT_DIR=%~dp0"
set "ARGS=%*"
if "%ARGS%"=="" set "ARGS=all"

rem 1) Git for Windows (Git Bash)
for %%P in (
    "%ProgramFiles%\Git\bin\bash.exe"
    "%ProgramFiles(x86)%\Git\bin\bash.exe"
    "%LOCALAPPDATA%\Programs\Git\bin\bash.exe"
    "%ProgramFiles%\Git\usr\bin\bash.exe"
) do (
    if exist %%P (
        echo [i] 使用 Git Bash: %%P
        %%P "%SCRIPT_DIR%install.sh" %ARGS%
        exit /b !ERRORLEVEL!
    )
)

where bash >nul 2>nul
if %ERRORLEVEL%==0 (
    echo [i] 使用 PATH 中的 bash
    bash "%SCRIPT_DIR%install.sh" %ARGS%
    exit /b %ERRORLEVEL%
)

rem 2) WSL
where wsl >nul 2>nul
if %ERRORLEVEL%==0 (
    call :ToWslPath "%SCRIPT_DIR%" WSLPATH
    echo [i] 使用 WSL: !WSLPATH!
    wsl bash -lc "cd \"!WSLPATH!\" && ./install.sh %ARGS%"
    exit /b %ERRORLEVEL!
)

echo [x] 未找到 bash（Git Bash）或 WSL。
echo     请安装其一后重试：
echo       Git for Windows : https://git-scm.com/download/win
echo       WSL             : wsl --install
exit /b 1

:ToWslPath
set "T=%~1"
set "DRIVE=%T:~0,1%"
for %%L in (a b c d e f g h i j k l m n o p q r s t u v w x y z) do (
    if /i "%DRIVE%"=="%%L" set "DRIVE=%%L"
)
set "REST=%T:~2%"
set "REST=%REST:\=/%"
set "%~2=/mnt/%DRIVE%%REST%"
exit /b 0
