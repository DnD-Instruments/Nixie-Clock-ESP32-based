# Прошивка часов на ESP32-S3

Общая прошивка семейства часов `801-810 - Nixie Clocks` (задумана как «ОС» для всех часов
на этом контроллере: общее ядро времени, RTC, DST; различия — тип индикатора и набор модулей).
Дом прошивки — изделие **801 SIX IN-12**. Правила версий, идентичности и совместимости — стандарт
`{ standarts }` (VERSIONING, MEMORY_PROTECTION, COMPATIBILITY, CRYPTO).

- Платформа: ESP32-S3 (16 MB), Arduino framework, PlatformIO.
- Репозиторий: `DnD-Instruments/Nixie-Clock-ESP32-based` (приватный).
- Выпуски: [RELEASES.md](RELEASES.md); [CHANGELOG.md](CHANGELOG.md) — история до 2026-11-30.

## Структура

| Папка / файл | Что |
| --- | --- |
| `src/`, `include/` | исходники (подсистемы `display/`, `menu/`) |
| `data/` | содержимое SPIFFS: звуки по умолчанию во внутренней памяти |
| `audio/` | подготовка звуков для microSD: `sd_card/` (готовые WAV и `_source_mp3`), `convert_hq.py`, `convert_mp3_to_wav.py` |
| `boards/` | описание платы ESP32-S3 16 MB |
| `web/` | страница веб-интерфейса, вшивается в прошивку |
| `scripts/` | скрипты сборки, OTA, выпуска |
| `releases/` | готовые выпуски |
| `standards/` | стандарт `{ standarts }` (submodule) |
| `docs/` | документация; начать с [docs/README.md](docs/README.md) |
| `_archive/` | устаревшее |

## Сборка

```
pio run -e esp32s3_16mb          # сборка (без интернета: scripts\pio_offline.cmd run -e esp32s3_16mb, docs/OFFLINE_BUILD.md)
pio run -e esp32s3_16mb -t upload        # прошивка по USB
pio run -e esp32s3_16mb_ota -t upload    # прошивка по OTA
```

Подробнее — [docs/ONBOARDING_AND_OTA.md](docs/ONBOARDING_AND_OTA.md).
