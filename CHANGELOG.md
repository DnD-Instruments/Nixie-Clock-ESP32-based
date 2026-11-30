# Changelog

All notable changes to this project are documented in this file.

> С 2026-11-30 версии ведутся по стандарту { standarts } (SemVer + зрелость, карточка device_card.json);
> выпуски фиксируются в [RELEASES.md](RELEASES.md) анкетой `device_card.py release`.
> Записи ниже — история в прежней схеме MCU.HW_VARIANT.RELEASE_TYPE.DATE (см. _archive/VERSIONING_old_scheme.md).

## [1.A0.3.251201] - 2025-12-01
### Done
- Базовая функциональность часов
- Поддержка внешних DS3231 + внутренних часов
- Автоматический выбор источника времени (в случае, если внешние часын не доступны, используються внутренние)
- NTP-синхронизация
- Поддержка DST и часовых поясов
- Будильники
- Энкодер и кнопка
- Отладочная информация и управление через терминал