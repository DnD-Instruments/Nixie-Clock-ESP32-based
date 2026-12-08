# Библиотеки — копии в проекте

Все сторонние библиотеки лежат здесь, в git, и из интернета не скачиваются (сборка должна идти на ПК без сети).
Скопированы 2026-12-08 из реестра PlatformIO; примеры, тесты и служебные файлы удалены, код не менялся.

| Папка | Библиотека | Версия | Источник |
|---|---|---|---|
| Adafruit BusIO | adafruit/Adafruit BusIO (нужна RTClib) | 1.17.4 | github.com/adafruit/Adafruit_BusIO |
| ArduinoJson | bblanchon/ArduinoJson | 7.4.2 | github.com/bblanchon/ArduinoJson |
| ESP32Encoder | madhephaestus/ESP32Encoder | 0.12.0 | github.com/madhephaestus/ESP32Encoder |
| NTPClient | arduino-libraries/NTPClient | 3.2.1 | github.com/arduino-libraries/NTPClient |
| RTClib | adafruit/RTClib | 2.1.4 | github.com/adafruit/RTClib |
| ezTime | ropg/ezTime | 0.8.3 | github.com/ropg/ezTime |

Обновлять только осознанно: заменить папку целиком, поправить версию в таблице, собрать и проверить на часах.
Платформа, компилятор и ядро Arduino — в `toolchain/` (вне git), см. `toolchain/README.md` и `docs/OFFLINE_BUILD.md`.
