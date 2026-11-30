# Прошивка часов на ESP32-S3

Общая прошивка семейства часов `801-810 - Nixie Clocks` (задумана как «ОС» для всех часов
на этом контроллере: общее ядро времени, RTC, DST; различия — тип индикатора и набор модулей).
Дом прошивки — изделие **801 SIX IN-12**. Правила версий, идентичности и совместимости — стандарт
`{ standarts }` (VERSIONING, MEMORY_PROTECTION, COMPATIBILITY, CRYPTO).

- Платформа: ESP32-S3 (16 MB), Arduino framework, PlatformIO.
- Репозиторий: `DnD-Instruments/Nixie-Clock-ESP32-based` (приватный).
- История изменений: [CHANGELOG.md](CHANGELOG.md).

## Структура

| Папка / файл | Что |
| --- | --- |
| `src/`, `include/` | исходники (подсистемы `display/`, `menu/`) |
| `data/` | содержимое SPIFFS: звуки по умолчанию во внутренней памяти |
| `audio/` | подготовка звуков для microSD: `sd_card/` (готовые WAV и `_source_mp3`), `convert_mp3_to_wav.py`, исходники звуков |
| `boards/` | описание платы ESP32-S3 16 MB |
| `scripts/` | скрипты сборки PlatformIO (OTA, заливка SPIFFS) |
| `docs/` | документация; начать с [docs/README.md](docs/README.md) |
| `_archive/` | устаревшее |

## Сборка

```
pio run -e esp32s3_16mb          # сборка
pio run -e esp32s3_16mb -t upload        # прошивка по USB
pio run -e esp32s3_16mb_ota -t upload    # прошивка по OTA
```

Подробнее — [docs/QUICKSTART.md](docs/QUICKSTART.md), [docs/ONBOARDING_AND_OTA.md](docs/ONBOARDING_AND_OTA.md).
