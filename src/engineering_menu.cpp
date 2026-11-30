#include "engineering_menu.h"
#include "menu/menu_manager.h"
#include "config.h"
#include "hardware.h"
#include "time_utils.h"
#include "ota_manager.h"
#include "platform_profile.h"
#include "audio_task.h"
#include "runtime_counter.h"
#include "display/nixie_6_spi.h"
#include "identity.h"
#include "profiles.h"
#include "version.h"
#include "version_config.h"

extern bool printEnabled;

enum EngineeringSubMenu {
    ENG_SUBMENU_NONE = 0,
    ENG_SUBMENU_IDENTITY,
    ENG_SUBMENU_HARDWARE,
    ENG_SUBMENU_TESTING,
    ENG_SUBMENU_COUNTERS
};

static EngineeringSubMenu engineeringSubMenu = ENG_SUBMENU_NONE;

static const char* getClockTypeName(ClockType type) {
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

static const char* getNix6OutputModeName(Nix6OutputMode mode) {
    switch (mode) {
        case NIX6_OUTPUT_STD: return "Стандартный";
        case NIX6_OUTPUT_REVERSE_INVERT: return "Обратный + инверсия нибблов";
        default: return "Unknown";
    }
}

static const char* getUiControlModeName(UiControlMode mode) {
    switch (mode) {
        case UI_CONTROL_BUTTON_ONLY: return "Кнопка";
        case UI_CONTROL_ENCODER_ONLY: return "Энкодер";
        case UI_CONTROL_ENCODER_BUTTON: return "Энкодер + кнопка";
        default: return "Unknown";
    }
}

static void printEngineeringSubmenuNavigation() {
    Serial.println("\nНавигация:");
    Serial.println("  back / b       - Назад в инженерное меню");
    Serial.println("  out / o       - Выход из режима настройки");
    Serial.println("=========================\n");
}

static bool handleEngineeringSubmenuNavigation(const String &command) {
    String cmd = command;
    cmd.trim();
    cmd.toLowerCase();

    if (cmd.equals("back") || cmd.equals("b")) {
        if (engineeringSubMenu == ENG_SUBMENU_TESTING) {
            if (platformGetCapabilities().sound_enabled && audioTaskIsRunning() && audioIsPlaying()) {
                audioStopPlayback();
            }
        }
        engineeringSubMenu = ENG_SUBMENU_NONE;
        printEngineeringMenu();
        return true;
    }

    if (handleCommonMenuCommands(command, nullptr)) {
        engineeringSubMenu = ENG_SUBMENU_NONE;
        return true;
    }

    return false;
}

static void printIdentityMenu() {
    const DeviceIdentity& id = identityGet();
    char hw[16];
    char mech[16];
    identityFormatHw(id.hw_revision, hw, sizeof(hw));
    identityFormatMech(id.mech_revision, mech, sizeof(mech));
    const VariantBinding* b = platformGetBinding();

    Serial.println("\n=== ИДЕНТИЧНОСТЬ УСТРОЙСТВА ===");
    Serial.printf("\nСостояние: %s", identityStateName(identityState()));
    Serial.printf("\nИзделие (PRODUCT_ID): %03u (0x%04X)", static_cast<unsigned>(id.product_id), id.product_id);
    Serial.printf("\nПлата (HW_REVISION): %s (0x%04X)", hw, id.hw_revision);
    Serial.printf("\nМеханика (MECH_REVISION): %s (0x%04X)", mech, id.mech_revision);
    Serial.printf("\nКриптосхема: %u", static_cast<unsigned>(id.crypto_scheme));
    Serial.printf("\nСерийный номер (PIN): %s", id.unit_serial[0] ? id.unit_serial : "нет (макет/образец)");
    Serial.printf("\nПрофиль: %s", b ? b->profile : "НЕ НАЙДЕН - безопасный режим");
    Serial.printf("\nПрошивка: %s (сборка %s), контракт %u.%u\n", FW_VERSION_STR, FW_VERSION_FULL,
                  static_cast<unsigned>((CFG_CONTRACT_VERSION >> 8) & 0xFF),
                  static_cast<unsigned>(CFG_CONTRACT_VERSION & 0xFF));

    Serial.println("\nЗапись (однократно при производстве):");
    Serial.println("  set <изделие> <плата> <механика> [PIN]   например: set 801 0.1 1.1");
    Serial.println("  pin <PIN>                                только PIN (пока не задан - без unlock)");
    Serial.println("  unlock                                   разрешить перезапись (на одну запись)");
    Serial.println("  profiles                                 таблица ролей (профилей) этой прошивки");
    Serial.println("После записи устройство перезагрузится, чтобы применить профиль.");
    printEngineeringSubmenuNavigation();
    Serial.print("> ");
}

static void printHardwareMenu() {
    const VariantBinding* b = platformGetBinding();
    const bool configurable = (b == nullptr) || b->modules_configurable;

    Serial.println("\n=== НАСТРОЙКИ ЖЕЛЕЗА ===\n");
    Serial.println("Тип часов и разводка выходов задаются профилем изделия (меню 1 - Идентичность).");

    Serial.print("\n╔═══════════════════════════════════════════════════════");
    Serial.print("\n║                ТЕКУЩИЕ ПАРАМЕТРЫ ЖЕЛЕЗА");
    Serial.print("\n╠═══════════════════════════════════════════════════════");
    Serial.printf("\n║ Профиль: %s", b ? b->profile : "не найден (безопасный режим)");
    Serial.printf("\n║ Тип часов: %s", getClockTypeName(config.clock_type));
    Serial.printf("\n║ Разрядов: %d", config.clock_digits);
    if (config.clock_type == CLOCK_TYPE_NIXIE && config.clock_digits == 6) {
        Serial.printf("\n║ Режим Nix 6: %s", getNix6OutputModeName(config.nix6_output_mode));
    }
    Serial.printf("\n║ Аудио/будильник: %s", config.audio_module_enabled ? "Есть" : "Нет");
    Serial.printf("\n║ IR датчик движения: %s", config.ir_sensor_enabled ? "Есть" : "Нет");
    Serial.printf("\n║ Управление: %s", getUiControlModeName(config.ui_control_mode));
    const bool nixieClockType = (config.clock_type == CLOCK_TYPE_NIXIE ||
                                 config.clock_type == CLOCK_TYPE_NIXIE_HAND);
    if (nixieClockType) {
        if (config.soft_transition_ms > 0) {
            Serial.printf("\n║ Мягкая смена цифр: %u мс", static_cast<unsigned>(config.soft_transition_ms));
        } else {
            Serial.print("\n║ Мягкая смена цифр: выкл (мгновенно)");
        }
    } else {
        Serial.printf("\n║ Мягкая смена цифр: Недоступно");
    }
    Serial.print("\n╚═══════════════════════════════════════════════════════\n\n");

    if (configurable) {
        Serial.println("Набор модулей (макет - модули подключаются по факту сборки):");
        Serial.println("1  audio <1/0>   - Наличие аудиоподсистемы (I2S/SD) и всех ф-й звука");
        Serial.println("2  <1/2/3>       - button / enc / enc+button");
        Serial.println("3  IR <1/0>      - Наличие датчика движения");
    } else {
        Serial.println("Набор модулей задан платой (профиль) и не меняется.");
    }
    Serial.println("4  Light sens cal- Калибровка датчика освещения");
    Serial.println("5  <0..600>      - мягкая смена цифр, мс (0 - мгновенно), например: 5 150");
    printEngineeringSubmenuNavigation();
    Serial.print("> ");
}

static void printTestingMenu() {
    Serial.println("\n=== ТЕСТИРОВАНИЕ ===\n");
    Serial.println("1  Воспроизведение звука. Источник: microSD");
    Serial.println("2  Воспроизведение звука. Источник: внутренняя память");
    Serial.println("3  Воспроизведение тонального звука (880Hz)");
    Serial.println("4  Остановить воспроизведение");
    printEngineeringSubmenuNavigation();
    Serial.print("> ");
}

static uint32_t getCurrentLocalDateYmd() {
    time_t nowUtc = getCurrentUTCTime();
    if (nowUtc == 0) {
        return 0;
    }

    time_t local = utcToLocal(nowUtc);
    struct tm tmLocal;
    gmtime_r(&local, &tmLocal);

    const uint32_t y = static_cast<uint32_t>(tmLocal.tm_year + 1900);
    const uint32_t m = static_cast<uint32_t>(tmLocal.tm_mon + 1);
    const uint32_t d = static_cast<uint32_t>(tmLocal.tm_mday);
    return (y * 10000UL) + (m * 100UL) + d;
}

static void printCountersMenu() {
    auto formatYmd = [](uint32_t ymd, char* out, size_t outSize) {
        if (ymd == 0) {
            strlcpy(out, "не задана", outSize);
            return;
        }
        uint32_t y = ymd / 10000;
        uint32_t m = (ymd / 100) % 100;
        uint32_t d = ymd % 100;
        snprintf(out, outSize, "%02lu.%02lu.%04lu",
                 static_cast<unsigned long>(d),
                 static_cast<unsigned long>(m),
                 static_cast<unsigned long>(y));
    };

    auto formatHm = [](uint64_t totalSeconds, char* out, size_t outSize) {
        const uint64_t hours = totalSeconds / 3600ULL;
        const uint64_t minutes = (totalSeconds % 3600ULL) / 60ULL;
        snprintf(out, outSize, "%llu:%02llu",
                 static_cast<unsigned long long>(hours),
                 static_cast<unsigned long long>(minutes));
    };

    char totalHm[32];
    char serviceHm[32];
    char lastServiceDate[24];
    formatHm(runtimeCounterGetTotalRunSeconds(), totalHm, sizeof(totalHm));
    formatHm(runtimeCounterGetLastServiceRunSeconds(), serviceHm, sizeof(serviceHm));
    formatYmd(runtimeCounterGetLastServiceDate(), lastServiceDate, sizeof(lastServiceDate));


    Serial.print("\n╔═══════════════════════════════════════════════════════");
    Serial.print("\n║                 ТЕКУЩИЕ ДАННЫЕ");
    Serial.print("\n╠═══════════════════════════════════════════════════════");
    Serial.printf("\n║  Количество включений: %lu", static_cast<unsigned long>(runtimeCounterGetBootCount()));
    Serial.printf("\n║  Моточасы: %s (ЧЧ:ММ)", totalHm);
    Serial.printf("\n║  Дата последнего сервиса: %s", lastServiceDate);
    Serial.printf("\n║  Моточасы при посл. сервисе: %s (ЧЧ:ММ)", serviceHm);
    Serial.print("\n╚═══════════════════════════════════════════════════════\n");

    Serial.println("\n1  Провести сервис");
    Serial.println("2  Сбросить все счётчики");
    Serial.println("3  Выход без изменений");
    printEngineeringSubmenuNavigation();
    Serial.print("> ");
}

// Таблица ролей (профилей), которые знает эта прошивка — из единого списка FW_PROFILES.
static void printProfilesTable() {
    const DeviceIdentity& id = identityGet();
    const VariantBinding* cur = platformGetBinding();
    Serial.println("\n=== ПРОФИЛИ (РОЛИ) ЭТОЙ ПРОШИВКИ ===");
    Serial.println("  Профиль    Изделие  Плата  Индикатор        Вывод Nix6                 Модули");
#define FW_PRINT_PROFILE(name, pid, hw, type, digits, nix6, cfg, audio, ir, ui)                     \
    {                                                                                              \
        char hwText[16];                                                                           \
        identityFormatHw(hw, hwText, sizeof(hwText));                                              \
        const bool isCurrent = cur && strcmp(cur->profile, name) == 0;                             \
        Serial.printf("%s %-10s %03u      %-6s %-6s x%-2u     %-26s %s\n", isCurrent ? "*" : " ",   \
                      name, static_cast<unsigned>(pid), hwText, platformClockTypeName(type),       \
                      static_cast<unsigned>(digits), getNix6OutputModeName(nix6),                  \
                      (cfg) ? "настраиваются (макет)" : "по профилю");                             \
    }
    FW_PROFILES(FW_PRINT_PROFILE)
#undef FW_PRINT_PROFILE
    char hw[16];
    identityFormatHw(id.hw_revision, hw, sizeof(hw));
    Serial.printf("\n* — текущий. Устройство: изделие %03u, плата %s%s\n",
                  static_cast<unsigned>(id.product_id), hw,
                  cur ? "" : " — нет подходящего профиля (безопасный режим)");
}

static bool handleIdentityMenu(const String &command) {
    if (handleEngineeringSubmenuNavigation(command)) return true;

    String cmd = command;
    cmd.trim();
    String lower = cmd;
    lower.toLowerCase();

    if (lower.equals("help") || lower.equals("?")) {
        printIdentityMenu();
        return true;
    }

    if (lower.equals("profiles")) {
        printProfilesTable();
        Serial.print("> ");
        return true;
    }

    if (lower.equals("unlock")) {
        identityUnlock();
        Serial.println("\n[ID] Перезапись разрешена на одну команду set");
        Serial.print("> ");
        return true;
    }

    if (lower.startsWith("pin ")) {
        String pin = cmd.substring(4);
        pin.trim();
        pin.toUpperCase();
        if (pin.length() == 0 || !identityValidateSerial(pin)) {
            Serial.println("\n[ID] Ошибка: PIN - символы 0-9 и A-Z без I, O, Q (SERIAL_NUMBERS 1)");
            Serial.print("> ");
            return true;
        }
        if (identityWriteSerial(pin.c_str())) {
            Serial.printf("\n[ID] PIN записан: %s\n", identityGet().unit_serial);
        } else {
            Serial.println("\n[ID] PIN не записан");
        }
        Serial.print("> ");
        return true;
    }

    if (lower.startsWith("set ")) {
        // set <изделие> <плата> <механика> [PIN]
        String args[4];
        int n = 0;
        String rest = cmd.substring(4);
        rest.trim();
        while (rest.length() > 0 && n < 4) {
            const int sp = rest.indexOf(' ');
            args[n++] = (sp < 0) ? rest : rest.substring(0, sp);
            rest = (sp < 0) ? String("") : rest.substring(sp + 1);
            rest.trim();
        }

        DeviceIdentity id = identityGet();
        if (n < 3 || rest.length() > 0 ||
            !identityParseProductId(args[0], id.product_id) ||
            !identityParseRevision(args[1], id.hw_revision) ||
            !identityParseRevision(args[2], id.mech_revision)) {
            Serial.println("\n[ID] Ошибка формата. Пример: set 801 0.1 1.1 [PIN]");
            Serial.print("> ");
            return true;
        }
        String pin = (n == 4) ? args[3] : String("");
        pin.toUpperCase();
        if (!identityValidateSerial(pin)) {
            Serial.println("\n[ID] Ошибка: PIN - символы 0-9 и A-Z без I, O, Q (SERIAL_NUMBERS 1)");
            Serial.print("> ");
            return true;
        }
        strlcpy(id.unit_serial, pin.c_str(), sizeof(id.unit_serial));
        id.crypto_scheme = CFG_CRYPTO_SCHEME_DEFAULT;

        if (!identityWrite(id)) {
            Serial.println("\n[ID] Запись отклонена (идентичность уже записана - нужен unlock) или ошибка NVS");
            Serial.print("> ");
            return true;
        }
        Serial.println("\n[ID] Идентичность записана. Перезагрузка для применения профиля...");
        (void)runtimeCounterSaveNow();
        delay(300);
        ESP.restart();
        return true;
    }

    Serial.println("Неизвестная команда. Введите 'help' для списка");
    Serial.print("> ");
    return true;
}

static bool handleHardwareMenu(const String &command) {
    if (handleEngineeringSubmenuNavigation(command)) return true;

    String cmd = command;
    cmd.trim();
    cmd.toLowerCase();

    if (cmd.equals("help") || cmd.equals("?")) {
        printHardwareMenu();
        return true;
    }

    // Модули переключаются только на макете (или без профиля - для диагностики).
    {
        const VariantBinding* b = platformGetBinding();
        const bool moduleCmd = cmd.startsWith("1 ") || cmd.startsWith("2 ") || cmd.startsWith("3 ") ||
                               cmd.startsWith("audio") || cmd.startsWith("ir ") ||
                               cmd.equals("button") || cmd.equals("enc") || cmd.equals("enc+button");
        if (moduleCmd && b != nullptr && !b->modules_configurable) {
            Serial.println("\n[HW] Набор модулей задан платой (профиль) и не меняется");
            Serial.print("> ");
            return true;
        }
    }

    if (cmd.equals("1 1") || cmd.equals("audio 1")) {
        config.audio_module_enabled = true;
        saveConfig();
        platformRefreshCapabilities();
        if (!audioTaskIsRunning()) {
            audioTaskStart();
        }
        Serial.println("\n[HW] Аудио/будильник: ВКЛЮЧЕНО");
        Serial.print("> ");
        return true;
    }

    if (cmd.equals("1 0") || cmd.equals("audio 0")) {
        config.audio_module_enabled = false;
        config.alarm1.enabled = false;
        config.alarm2.enabled = false;
        saveConfig();
        platformRefreshCapabilities();
        if (audioTaskIsRunning()) {
            audioTaskStop();
        }
        Serial.println("\n[HW] Аудио/будильник: ОТКЛЮЧЕНО");
        Serial.print("> ");
        return true;
    }

    if (cmd.equals("2 1") || cmd.equals("button")) {
        config.ui_control_mode = UI_CONTROL_BUTTON_ONLY;
        saveConfig();
        Serial.println("\n[HW] Управление: КНОПКА");
        Serial.print("> ");
        return true;
    }

    if (cmd.equals("2 2") || cmd.equals("enc")) {
        config.ui_control_mode = UI_CONTROL_ENCODER_ONLY;
        saveConfig();
        Serial.println("\n[HW] Управление: ЭНКОДЕР");
        Serial.print("> ");
        return true;
    }

    if (cmd.equals("2 3") || cmd.equals("enc+button")) {
        config.ui_control_mode = UI_CONTROL_ENCODER_BUTTON;
        saveConfig();
        Serial.println("\n[HW] Управление: ЭНКОДЕР + КНОПКА");
        Serial.print("> ");
        return true;
    }

    if (cmd.equals("3 1") || cmd.equals("ir 1")) {
        config.ir_sensor_enabled = true;
        saveConfig();
        Serial.println("\n[HW] IR датчик движения: ВКЛЮЧЕНО");
        Serial.print("> ");
        return true;
    }

    if (cmd.equals("3 0") || cmd.equals("ir 0")) {
        config.ir_sensor_enabled = false;
        saveConfig();
        Serial.println("\n[HW] IR датчик движения: ОТКЛЮЧЕНО");
        Serial.print("> ");
        return true;
    }

    if (cmd.equals("4") || cmd.equals("light sens cal")) {
        Serial.println("\n[HW] Калибровка датчика освещения: -=В разработке=-");
        Serial.print("> ");
        return true;
    }

    // 5 <мс> / disp fx <мс> — длительность плавной смены цифр (0 — мгновенно).
    // disp fx on/off оставлены как алиасы: on — 150 мс, off — 0.
    if (cmd.startsWith("5 ") || cmd.startsWith("disp fx ")) {
        String arg = cmd.startsWith("5 ") ? cmd.substring(2) : cmd.substring(8);
        arg.trim();
        long ms = -1;
        if (arg.equals("on")) {
            ms = 150;
        } else if (arg.equals("off")) {
            ms = 0;
        } else if (arg.length() > 0 && arg.length() <= 3) {
            bool digits = true;
            for (size_t i = 0; i < arg.length(); ++i) digits = digits && isDigit(arg[i]);
            if (digits) ms = arg.toInt();
        }
        if (ms < 0 || ms > NIXIE6_TRANSITION_MAX_MS) {
            Serial.printf("\n[DISP][FX] Ошибка: укажите 0..%d мс, например: 5 150\n", NIXIE6_TRANSITION_MAX_MS);
            Serial.print("> ");
            return true;
        }

        const bool nixieClockType = (config.clock_type == CLOCK_TYPE_NIXIE ||
                                     config.clock_type == CLOCK_TYPE_NIXIE_HAND);
        if (ms > 0 && !nixieClockType) {
            Serial.println("\n[DISP][FX] Опция доступна только для часов Nixie");
            Serial.print("> ");
            return true;
        }

        config.soft_transition_ms = static_cast<uint16_t>(ms);
        nixie6SetTransitionDurationMs(config.soft_transition_ms);
        saveConfig();
        if (ms == 0) {
            Serial.println("\n[DISP][FX] Мягкая смена цифр: выкл (мгновенно)");
        } else {
            Serial.printf("\n[DISP][FX] Мягкая смена цифр: %ld мс\n", ms);
        }
        Serial.print("> ");
        return true;
    }

    Serial.println("Неизвестная команда. Введите 'help' для списка");
    Serial.print("> ");
    return true;
}

static bool handleTestingMenu(const String &command) {
    if (handleEngineeringSubmenuNavigation(command)) return true;

    String cmd = command;
    cmd.trim();
    cmd.toLowerCase();

    if (cmd.equals("help") || cmd.equals("?")) {
        printTestingMenu();
        return true;
    }

    auto printPromptAfterAudioKick = [](uint32_t waitMs = 180) {
        const uint32_t startedAt = millis();
        while ((millis() - startedAt) < waitMs) {
            if (audioIsPlaying()) {
                break;
            }
            delay(5);
        }
        Serial.print("\n> ");
    };

    auto waitToneCompletionAndPrintPrompt = []() {
        // 1) Коротко ждём, пока команда реально начнёт играть.
        const uint32_t startWaitMs = 400;
        const uint32_t t0 = millis();
        while ((millis() - t0) < startWaitMs) {
            if (audioIsPlaying()) {
                break;
            }
            delay(5);
        }

        // 2) Для тонального теста ждём завершение, но с безопасным таймаутом.
        const uint32_t finishWaitMs = 2500;
        const uint32_t t1 = millis();
        while (audioIsPlaying() && (millis() - t1) < finishWaitMs) {
            delay(10);
        }

        Serial.print("\n> ");
    };

    if (cmd.equals("1") || cmd.equals("sound sd")) {
        if (!platformGetCapabilities().sound_enabled) {
            Serial.println("\n[TEST] Аудиоподсистема отключена в инженерном меню");
            Serial.print("> ");
            return true;
        }

        if (!audioTaskIsRunning()) {
            audioTaskStart();
        }

        AudioStartStatus st = audioPlayFromSdTest();
        if (st == AudioStartStatus::Queued) {
            Serial.println("\n[TEST] Запущено воспроизведение с microSD");
            printPromptAfterAudioKick();
        } else if (st == AudioStartStatus::ErrorSdCardUnavailable) {
            Serial.println("\n[AUDIO] Ошибка: microSD карта не найдена либо повреждена");
            Serial.print("> ");
        } else if (st == AudioStartStatus::ErrorSdAudioNotFound) {
            Serial.println("\n[AUDIO] Ошибка: аудиофайлы на microSD карте не найдены");
            Serial.print("> ");
        } else {
            Serial.printf("\n[AUDIO] Ошибка запуска теста microSD: %s\n", audioStartStatusName(st));
            Serial.print("> ");
        }
        return true;
    }

    if (cmd.equals("2") || cmd.equals("sound flash")) {
        if (!platformGetCapabilities().sound_enabled) {
            Serial.println("\n[TEST] Аудиоподсистема отключена в инженерном меню");
            Serial.print("> ");
            return true;
        }

        if (!audioTaskIsRunning()) {
            audioTaskStart();
        }

        AudioStartStatus st = audioPlayFromFlashTest();
        if (st == AudioStartStatus::Queued) {
            Serial.print("\n[TEST] Запущено воспроизведение из внутренней памяти");
            printPromptAfterAudioKick();
        } else if (st == AudioStartStatus::ErrorFlashFsUnavailable) {
            Serial.print("\n[AUDIO] Ошибка: внутренняя память недоступна либо повреждена");
            Serial.print("> ");
        } else if (st == AudioStartStatus::ErrorFlashFileNotFound) {
            Serial.print("\n[AUDIO] Ошибка: аудиофайл во внутренней памяти не найден");
            Serial.print("> ");
        } else {
            Serial.printf("\n[AUDIO] Ошибка запуска теста внутренней памяти: %s\n", audioStartStatusName(st));
            Serial.print("> ");
        }
        return true;
    }

    if (cmd.equals("3") || cmd.equals("sound tone")) {
        if (!platformGetCapabilities().sound_enabled) {
            Serial.println("\n[TEST] Аудиоподсистема отключена в инженерном меню");
            Serial.print("> ");
            return true;
        }

        if (!audioTaskIsRunning()) {
            audioTaskStart();
        }

        if (audioPlayTestTone()) {
            Serial.println("\n[TEST] Запущен тональный тест: 880Hz");
            waitToneCompletionAndPrintPrompt();
        } else {
            Serial.println("\n[AUDIO] Ошибка: не удалось отправить команду тонального теста");
            Serial.print("> ");
        }
        return true;
    }

    if (cmd.equals("4") || cmd.equals("stop")) {
        if (audioTaskIsRunning() && audioIsPlaying()) {
            audioStopPlayback();
            Serial.println("\n[TEST] Команда остановки звука отправлена");
        } else {
            Serial.println("\n[TEST] Воспроизведение не активно");
        }
        Serial.print("> ");
        return true;
    }

    Serial.println("Неизвестная команда. Введите 'help' для списка");
    Serial.print("> ");
    return true;
}

static bool handleCountersMenu(const String &command) {
    if (handleEngineeringSubmenuNavigation(command)) return true;

    String cmd = command;
    cmd.trim();
    cmd.toLowerCase();

    if (cmd.equals("help") || cmd.equals("?")) {
        printCountersMenu();
        return true;
    }

    if (cmd.equals("1") || cmd.equals("service")) {
        uint32_t ymd = getCurrentLocalDateYmd();
        if (ymd == 0) {
            Serial.println("\n[COUNTERS] Ошибка: текущая дата неизвестна (время не установлено) - сервис не отмечен.");
            printCountersMenu();
            return true;
        }
        if (runtimeCounterMarkService(ymd)) {
            Serial.println("\n[COUNTERS] Сервис отмечен.");
        } else {
            Serial.println("\n[COUNTERS] Ошибка: не удалось сохранить отметку сервиса.");
        }
        printCountersMenu();
        return true;
    }

    if (cmd.equals("2") || cmd.equals("reset")) {
        if (runtimeCounterResetAll()) {
            Serial.println("\n[COUNTERS] Все счётчики сброшены.");
        } else {
            Serial.println("\n[COUNTERS] Ошибка: не удалось сбросить счётчики.");
        }
        printCountersMenu();
        return true;
    }

    if (cmd.equals("3") || cmd.equals("exit")) {
        engineeringSubMenu = ENG_SUBMENU_NONE;
        printEngineeringMenu();
        return true;
    }

    Serial.println("Неизвестная команда. Введите 'help' для списка");
    Serial.print("> ");
    return true;
}

void enterEngineeringMenu() {
    inMenuMode = true;
    printEnabled = false;
    currentMenuState = MENU_ENGINEERING;

    // Автоматически открываем OTA окно на 1 час только при наличии WiFi.
    if (!otaIsEnabled()) {
        if (!otaEnable(3600UL * 1000UL)) {
            Serial.println("\n[OTA] Нет соединения по WiFi, инженерное меню открывается без OTA-окна.");
        }
    }

    printEngineeringMenu();
}

void printEngineeringMenu() {
    Serial.println("\n\n=== ИНЖЕНЕРНОЕ МЕНЮ ===");
    Serial.println();
    Serial.println("1  Идентичность устройства (изделие, плата, механика, PIN)");
    Serial.println("2  Настройки железа");
    Serial.println("3  Тестирование");
    Serial.println("4  Сервис и моточасы");
    printMappingMenuCommands();
    Serial.print("> ");
}

void handleEngineeringMenu(String command) {
    if (engineeringSubMenu == ENG_SUBMENU_IDENTITY) {
        handleIdentityMenu(command);
        return;
    }
    if (engineeringSubMenu == ENG_SUBMENU_HARDWARE) {
        handleHardwareMenu(command);
        return;
    }
    if (engineeringSubMenu == ENG_SUBMENU_TESTING) {
        handleTestingMenu(command);
        return;
    }
    if (engineeringSubMenu == ENG_SUBMENU_COUNTERS) {
        handleCountersMenu(command);
        return;
    }

    if (handleCommonMenuCommands(command, printEngineeringMenu)) return;

    if (command.equals("1")) {
        engineeringSubMenu = ENG_SUBMENU_IDENTITY;
        printIdentityMenu();
        return;
    } else if (command.equals("2")) {
        engineeringSubMenu = ENG_SUBMENU_HARDWARE;
        printHardwareMenu();
        return;
    } else if (command.equals("3")) {
        engineeringSubMenu = ENG_SUBMENU_TESTING;
        printTestingMenu();
        return;
    } else if (command.equals("4")) {
        engineeringSubMenu = ENG_SUBMENU_COUNTERS;
        printCountersMenu();
        return;
    } else if (command.equals("time") || command.equals("t")) {
        printTime();
        return;
    } else {
        Serial.println("Неизвестная команда. Введите 'help' для списка");
    }

    Serial.print("> ");
}
