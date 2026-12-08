@echo off
rem Python из toolchain\pio-core с пакетами PlatformIO (esptool, pyserial...) — без интернета.
rem Пример: scripts\py_offline.cmd scripts\make_release.py
setlocal
set "CORE=%~dp0..\toolchain\pio-core"
if not exist "%CORE%\python3\python.exe" (
  echo toolchain\pio-core не найден: см. docs\OFFLINE_BUILD.md
  exit /b 1
)
set "PLATFORMIO_CORE_DIR=%CORE%"
set "PYTHONPATH=%CORE%\penv\Lib\site-packages"
set "PYTHONUTF8=1"
set "PYTHONIOENCODING=utf-8"
"%CORE%\python3\python.exe" %*
