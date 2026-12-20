@echo off
setlocal EnableExtensions
cd /d "%~dp0"

rem One-click launcher: builds the native core if needed, then starts the
rem Graphest server and opens the browser. Extra arguments are passed to run.py.
title Graphest

set "ROOT=%~dp0"
set "ROOT=%ROOT:\=/%"

if not exist "build\core\graphest_core.dll" (
  echo [graphest] Native core not found. Building with MSYS2 UCRT64...
  if not exist "C:\msys64\usr\bin\bash.exe" (
    echo [graphest] MSYS2 bash was not found at C:\msys64\usr\bin\bash.exe.
    echo [graphest] Install MSYS2 UCRT64 and run: bash scripts/build_core.sh
    pause
    exit /b 1
  )
  "C:\msys64\usr\bin\bash.exe" -lc "cd '%ROOT%' && bash scripts/build_core.sh"
  if errorlevel 1 (
    echo [graphest] Build failed. See the messages above.
    pause
    exit /b 1
  )
)

set "PY="
if exist "%LOCALAPPDATA%\Programs\Python\Python313\python.exe" set "PY=%LOCALAPPDATA%\Programs\Python\Python313\python.exe"
if not defined PY (
  for /d %%D in ("%LOCALAPPDATA%\Programs\Python\Python3*") do (
    if not defined PY if exist "%%~D\python.exe" set "PY=%%~D\python.exe"
  )
)
if not defined PY set "PY=python"

if defined GRAPHEST_NO_OPEN (
  "%PY%" "%~dp0run.py" %*
) else (
  "%PY%" "%~dp0run.py" --open %*
)
if errorlevel 1 pause
endlocal
