@echo off
REM Builds cxxe from its sources with MinGW gcc.
REM Usage: Compiler\Build.bat [output]   (default: cxxe.exe at the root)
setlocal enabledelayedexpansion
set "ROOT=%~dp0"
set "OUT=%~1"
if "%OUT%"=="" set "OUT=%ROOT%..\cxxe.exe"
for %%F in ("%OUT%") do set "OUTDIR=%%~dpF"

if not exist "%OUTDIR%" mkdir "%OUTDIR%"

REM The source list goes through a response file: it would not fit on a
REM command line from a long path. gcc wants forward slashes there.
set "RSP=%TEMP%\cxxe-sources-%RANDOM%.rsp"
(for /r "%ROOT%Src" %%F in (*.c) do (
    set "SRC=%%F"
    echo "!SRC:\=/!"
)) > "%RSP%"
gcc -std=c11 -O2 -Wall -Wextra -I"%ROOT%Src" "@%RSP%" -o "%OUT%"
set "RESULT=%ERRORLEVEL%"
del "%RSP%"
if not "%RESULT%"=="0" exit /b %RESULT%

REM The standard headers are searched next to the executable.
xcopy /e /i /y /q "%ROOT%stde" "%OUTDIR%stde" >nul
exit /b %ERRORLEVEL%
