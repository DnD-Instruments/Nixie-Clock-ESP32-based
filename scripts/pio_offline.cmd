@echo off
rem Сборка без интернета: PlatformIO, Python, платформа и компилятор из toolchain\pio-core (вне git).
rem Примеры:  scripts\pio_offline.cmd run -e esp32s3_16mb
rem           scripts\pio_offline.cmd run -e esp32s3_16mb -t upload
rem Подробности: docs\OFFLINE_BUILD.md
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
set "PLATFORMIO_SETTING_CHECK_PLATFORMIO_INTERVAL=0"
set "PLATFORMIO_SETTING_CHECK_PRUNE_SYSTEM_THRESHOLD=0"
set "PLATFORMIO_SETTING_ENABLE_TELEMETRY=No"
"%CORE%\python3\python.exe" -m platformio %*
