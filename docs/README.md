# Документация прошивки

Сверена с кодом 2026-12-05 (1.12.1-beta).

## Начать здесь

| Документ | О чём |
| --- | --- |
| [ONBOARDING_AND_OTA.md](ONBOARDING_AND_OTA.md) | сборка, первая прошивка по USB, первое включение, обновление по сети, выпуск |
| [SYSTEM_ARCHITECTURE.md](SYSTEM_ARCHITECTURE.md) | модули, задачи, хранение данных, профили |
| [GPIO_PINOUT.md](GPIO_PINOUT.md) | пины макета 0.1 |
| [HW_REQUIREMENTS_1.1.md](HW_REQUIREMENTS_1.1.md) | требования к плате 1.1 и предложенная карта пинов |
| [OFFLINE_BUILD.md](OFFLINE_BUILD.md) | сборка без интернета: библиотеки в `lib/`, платформа в `toolchain/` |
| [FIRMWARE_SIGNING.md](FIRMWARE_SIGNING.md) | подпись прошивки (схема open), ключи, проверка на часах |

## Работа часов

| Документ | О чём |
| --- | --- |
| [WEB_UI.md](WEB_UI.md) | веб-интерфейс, сеть, HTTP API, доступ |
| [technical/COMMANDS.md](technical/COMMANDS.md) | все команды терминала и веба |
| [technical/ENGINEERING_MENU.md](technical/ENGINEERING_MENU.md) | инженерное меню `em` (кабель) и команды `svc` |
| [BUTTONS_AND_SCREENS.md](BUTTONS_AND_SCREENS.md) | что делает кнопка, какие экраны есть на лампах |
| [SOUND_FILES.md](SOUND_FILES.md) | звуки: карта microSD, имена, формат, подготовка |
| [AUTO_BRIGHTNESS.md](AUTO_BRIGHTNESS.md) | автояркость по VEML7700 |
| [technical/ALARM_SYSTEM.md](technical/ALARM_SYSTEM.md) | будильники, бой, приоритеты звука |
| [technical/TIME_MANAGER.md](technical/TIME_MANAGER.md) | DS3231, NTP, режим батарейки, подстройка хода |
| [technical/TIMEZONE_SYSTEM.md](technical/TIMEZONE_SYSTEM.md) | часовые пояса и летнее время |

## Планы и правила

| Документ | О чём |
| --- | --- |
| [CONTRACT.md](CONTRACT.md) | контракт обмена и история его изменений |
| [ROADMAP.md](ROADMAP.md) | что впереди и открытые проверки |
| [ARCHITECTURE_FAMILY.md](ARCHITECTURE_FAMILY.md) | как прошивка станет общей для семейства |

Версии ведутся по стандарту `{ standarts }` (VERSIONING), выпуски — в [../RELEASES.md](../RELEASES.md).
Дублирующих документов не заводить: один предмет — один файл.
