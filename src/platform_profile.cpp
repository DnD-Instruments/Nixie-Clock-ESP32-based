#include "diag.h"
#include "console_io.h"
#include "platform_profile.h"
#include "config.h"
#include "profiles.h"

// Таблица привязки профилей (COMPATIBILITY §6: данные + стратегия, без if (profile == …) по коду).
// Строится из единого списка FW_PROFILES (profiles.h), из него же — дескриптор образа для OTA.
#define FW_BINDING(name, pid, hw, type, digits, nix6, cfg, audio, ir, ui) \
    {name, pid, hw, type, digits, nix6, cfg, audio, ir, ui},
static const VariantBinding kBindings[] = { FW_PROFILES(FW_BINDING) };

static const VariantBinding* g_binding = nullptr;
static bool g_profileResolved = false;

static PlatformCapabilities g_caps = {
    true,  // display_enabled
    true,  // display_supports_nixie_tuning
    true,  // sound_enabled
    true,  // alarm_enabled
    true,  // controls_enabled
    true,  // button_enabled
    true,  // encoder_enabled
    true   // display_navigation_enabled
};

bool platformResolveProfile() {
    const DeviceIdentity& id = identityGet();
    g_binding = nullptr;
    for (const VariantBinding& b : kBindings) {
        if (b.product_id == id.product_id && fwHwRevisionMatches(id.hw_revision, b.hw_revision) &&
            id.crypto_scheme == CFG_CRYPTO_SCHEME_DEFAULT) {
            g_binding = &b;
            break;
        }
    }
    g_profileResolved = true;

    char hw[16];
    identityFormatHw(id.hw_revision, hw, sizeof(hw));
    if (g_binding) {
        Console.printf("\n[ID] Изделие %03u, плата %s -> профиль %s",
                      static_cast<unsigned>(id.product_id), hw, g_binding->profile);
    } else {
        Console.printf("\n[ID][ERR] Изделие %03u, плата %s: профиль не найден — БЕЗОПАСНЫЙ РЕЖИМ"
                      " (индикаторы и звук отключены, доступна консоль)",
                      static_cast<unsigned>(id.product_id), hw);
    }
    platformRefreshCapabilities();
    return g_binding != nullptr;
}

const VariantBinding* platformGetBinding() { return g_binding; }

const VariantBinding* platformFindProfile(uint16_t productId, uint16_t hwRevision) {
    for (const VariantBinding& b : kBindings) {
        if (b.product_id == productId && fwHwRevisionMatches(hwRevision, b.hw_revision)) return &b;
    }
    return nullptr;
}

const char* platformProductName(uint16_t productId) {
    // Имена изделий семейства — как в реестре PRODUCTS.md (номер изделия и так в PIN)
    switch (productId) {
        case 0x0321: return "Nixie Clock SIX IN-12";   // 801
        default: return nullptr;
    }
}

uint16_t platformHwForMajor(uint16_t productId, uint8_t hwMajor) {
    for (const VariantBinding& b : kBindings) {
        if (b.product_id == productId && (b.hw_revision >> 12) == hwMajor) return b.hw_revision;
    }
    return 0xFFFF;
}
bool platformIsSafeMode() { return g_profileResolved && g_binding == nullptr; }

const char* platformClockTypeName(ClockType type) {
    switch (type) {
        case CLOCK_TYPE_NIXIE: return "Nixie";
        case CLOCK_TYPE_NIXIE_HAND: return "Nixie hand";
        case CLOCK_TYPE_CYCLOTRON: return "Cyclotron";
        case CLOCK_TYPE_VERTICAL: return "Vertical";
        case CLOCK_TYPE_MECH_2: return "Mech 2";
        case CLOCK_TYPE_MECH_PEND: return "Mech pend";
        default: return "Unknown";
    }
}

const char* platformUiControlModeName(UiControlMode mode) {
    switch (mode) {
        case UI_CONTROL_BUTTON_ONLY: return "Кнопка";
        case UI_CONTROL_ENCODER_ONLY: return "Энкодер";
        case UI_CONTROL_ENCODER_BUTTON: return "Энкодер + кнопка";
        default: return "Unknown";
    }
}

void platformRefreshCapabilities() {
    // Аппаратная конфигурация берётся из профиля, а не из пользовательских настроек:
    // поля config.* перезаписываются, чтобы весь остальной код видел одно и то же.
    if (g_binding) {
        config.clock_type = g_binding->clock_type;
        config.clock_digits = g_binding->clock_digits;
        config.nix6_output_mode = g_binding->nix6_output_mode;
        if (!g_binding->modules_configurable) {
            config.audio_module_enabled = g_binding->audio;
            config.ir_sensor_enabled = g_binding->ir_sensor;
            config.ui_control_mode = g_binding->ui_control_mode;
        }
    }

    const bool safe = platformIsSafeMode();

    // Базовые модули
    g_caps.display_enabled = !safe;
    g_caps.sound_enabled = !safe && config.audio_module_enabled && !diagDegraded();   // щадящий режим — без звука
    g_caps.alarm_enabled = g_caps.sound_enabled;

    // Управление
    g_caps.button_enabled =
        (config.ui_control_mode == UI_CONTROL_BUTTON_ONLY) ||
        (config.ui_control_mode == UI_CONTROL_ENCODER_BUTTON);

    g_caps.encoder_enabled =
        (config.ui_control_mode == UI_CONTROL_ENCODER_ONLY) ||
        (config.ui_control_mode == UI_CONTROL_ENCODER_BUTTON);
    // Энкодер есть, только если он есть у платы (профиль); настройка пользователя его не включит
    if (g_binding && g_binding->ui_control_mode == UI_CONTROL_BUTTON_ONLY) {
        g_caps.encoder_enabled = false;
        g_caps.button_enabled = true;
    }
    g_caps.controls_enabled = g_caps.button_enabled || g_caps.encoder_enabled;

    // Возможности, зависящие от типа часов
    g_caps.display_supports_nixie_tuning = !safe && (config.clock_type == CLOCK_TYPE_NIXIE);

    // Навигация по экранам актуальна только для Nixie 6
    g_caps.display_navigation_enabled =
        !safe &&
        (config.clock_type == CLOCK_TYPE_NIXIE) &&
        (config.clock_digits == 6) &&
        g_caps.controls_enabled;
}

const PlatformCapabilities& platformGetCapabilities() {
    return g_caps;
}
