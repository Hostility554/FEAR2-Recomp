@echo off
rem Windows launcher for prepare_game.py (same folder).
rem   Double-click it and answer the two questions, or:
rem   prepare_game.bat "<FEAR 2 game folder>" "<SD card root>" [--nro FEAR2.nro] [--no-copy]
rem A FEAR2.nro placed next to this file is copied to the SD card automatically.
setlocal
set "HERE=%~dp0"
set "PY="
where py >nul 2>nul && set "PY=py -3"
if not defined PY where python >nul 2>nul && set "PY=python"
if not defined PY (
    echo Python 3 was not found. Install it from https://www.python.org/downloads/
    echo and tick "Add python.exe to PATH" during setup, then run this again.
    pause
    exit /b 1
)
if not "%~1"=="" (
    %PY% "%HERE%prepare_game.py" %*
    exit /b %errorlevel%
)

set /p "GAME=FEAR 2 game folder (you can drag it into this window): "
set /p "OUT=SD card drive or output folder, e.g. E:\ : "
rem Drop any quotes, then a trailing backslash ("E:\" would escape the closing quote).
set "GAME=%GAME:"=%"
set "OUT=%OUT:"=%"
if "%GAME:~-1%"=="\" set "GAME=%GAME:~0,-1%"
if "%OUT:~-1%"=="\" set "OUT=%OUT%."
if exist "%HERE%FEAR2.nro" (
    %PY% "%HERE%prepare_game.py" "%GAME%" "%OUT%" --nro "%HERE%FEAR2.nro"
) else (
    %PY% "%HERE%prepare_game.py" "%GAME%" "%OUT%"
)
pause
