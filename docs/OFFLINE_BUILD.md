# Сборка без интернета

Требование (2026-12-08): прошивка собирается на ПК, полностью отключённом от интернета. Всё, от чего
зависит сборка, хранится локально.

## Что где лежит

| Что | Где | В git |
|---|---|---|
| Исходники, веб, скрипты, стандарты | `SW/` | да |
| Сторонние библиотеки (точные версии) | `SW/lib/` — список и версии в `lib/README.md` | да |
| Python 3.11, PlatformIO 6.2.0, платформа espressif32 7.0.1, ядро Arduino 2.0.17 (3.20017.241212), компилятор xtensa-esp32s3 8.4.0, esptool, mkspiffs | `SW/toolchain/pio-core/` (~2 ГБ) | нет (слишком большой) |
| Пароли и ключ подписи | `SW/secrets.ini`, `SW/keys/` | нет |

`toolchain/` и ключи нужно держать в резервной копии вместе с проектом (архив папки `SW` целиком).

## Как собирать

Из папки `SW` (cmd или PowerShell):

```
scripts\pio_offline.cmd run -e esp32s3_16mb              # сборка
scripts\pio_offline.cmd run -e esp32s3_16mb -t upload    # прошивка по USB
scripts\pio_offline.cmd run -e esp32s3_16mb_ota -t upload  # прошивка по сети
scripts\py_offline.cmd scripts\make_release.py           # выпуск (нужен тег на HEAD)
```

Скрипты запускают Python и PlatformIO из `toolchain/pio-core` и ничего не скачивают: версии платформы
и библиотек закреплены в `platformio.ini`, библиотеки берутся из `lib/`. Проверено 2026-12-08: полная
сборка с заблокированным доступом в сеть проходит.

VS Code с расширением PlatformIO по-прежнему работает со своей папкой `%USERPROFILE%\.platformio`;
офлайн-гарантия — только у скриптов выше.

## Как пересоздать toolchain (когда есть интернет)

1. Установить PlatformIO (VS Code или установщик), собрать проект один раз — скачаются нужные версии.
2. Скопировать из `%USERPROFILE%\.platformio` в `SW\toolchain\pio-core`: `python3`, `penv`,
   `platforms\espressif32`, а из `packages` — `framework-arduinoespressif32`, `tool-esptoolpy`,
   `tool-mkfatfs`, `tool-mklittlefs`, `tool-mkspiffs`, `tool-openocd-esp32`, `tool-scons`,
   `toolchain-riscv32-esp`, `toolchain-xtensa-esp32s3`.
3. Проверить: `scripts\pio_offline.cmd system info` — «PlatformIO Core Directory» указывает на `toolchain\pio-core`.

Обновлять платформу или библиотеки — только осознанно: поменять версию в `platformio.ini` / папку в
`lib/`, пересоздать toolchain, собрать и проверить на часах.
