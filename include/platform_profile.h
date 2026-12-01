#pragma once

#include <Arduino.h>
#include "config.h"
#include "identity.h"

struct PlatformCapabilities {
    bool display_enabled;
    bool display_supports_nixie_tuning;
    bool sound_enabled;
    bool alarm_enabled;

    bool controls_enabled;
    bool button_enabled;
    bool encoder_enabled;
    bool display_navigation_enabled;
};

// Привязка профиля совместимости к поведению (COMPATIBILITY §2, §6): одна строка таблицы —
// одна поддержанная конфигурация (изделие + плата). Профили те же, что в device_card.json.
struct VariantBinding {
    const char*    profile;       // имя профиля из device_card.json
    uint16_t       product_id;    // номер изделия
    uint16_t       hw_revision;   // ревизия платы (сравнение по маске, VERSIONING §7)
    ClockType      clock_type;    // тип индикатора — задаётся изделием
    uint8_t        clock_digits;
    Nix6OutputMode nix6_output_mode;  // разводка выходов — задаётся платой
    // Набор модулей. На макете (плата 0.y) модули собираются из готовых блоков и включаются
    // в инженерном меню; на печатной плате набор фиксирован этой строкой.
    bool           modules_configurable;
    bool           audio;
    bool           ir_sensor;
    UiControlMode  ui_control_mode;
};

// Опознавание изделия при старте (после identityInit и initConfiguration):
// ищет профиль под идентичность устройства. Нет профиля — отказ по умолчанию (P3):
// безопасный режим без вывода на индикаторы и звука, доступны только консоль и сервис.
bool platformResolveProfile();
const VariantBinding* platformGetBinding();   // nullptr в безопасном режиме
// Профиль этой прошивки под изделие и плату (сравнение по маске) — для проверки PIN до записи
const VariantBinding* platformFindProfile(uint16_t productId, uint16_t hwRevision);
// Полная ревизия платы из профиля по мажору (PIN хранит только мажор); 0xFFFF — нет такого
uint16_t platformHwForMajor(uint16_t productId, uint8_t hwMajor);
// Читаемое имя изделия (по реестру PRODUCTS.md); nullptr — изделие неизвестно прошивке
const char* platformProductName(uint16_t productId);
bool platformIsSafeMode();

void platformRefreshCapabilities();
const PlatformCapabilities& platformGetCapabilities();

const char* platformClockTypeName(ClockType type);
const char* platformUiControlModeName(UiControlMode mode);
