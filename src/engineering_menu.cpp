#include "console_io.h"
#include "led_strip.h"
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
#include "web_server.h"
#include "lamp_counter.h"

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
    Console.println("\nНавигация:");
    Console.println("  back / b       - Назад в инженерное меню");
    Console.println("  out / o       - Выход из режима настройки");
    Console.println("=========================\n");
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

    Console.println("\n=== ИДЕНТИЧНОСТЬ УСТРОЙСТВА ===");
    Console.printf("\nСостояние: %s", identityStateName(identityState()));
    Console.printf("\nИзделие (PRODUCT_ID): %03u (0x%04X)", static_cast<unsigned>(id.product_id), id.product_id);
    Console.printf("\nПлата (HW_REVISION): %s (0x%04X)", hw, id.hw_revision);
    Console.printf("\nМеханика (MECH_REVISION): %s (0x%04X)", mech, id.mech_revision);
    Console.printf("\nКриптосхема: %u", static_cast<unsigned>(id.crypto_scheme));
    Console.printf("\nСерийный номер (PIN): %s", id.unit_serial[0] ? id.unit_serial : "нет (макет/образец)");
    Console.printf("\nПрофиль: %s", b ? b->profile : "НЕ НАЙДЕН - безопасный режим");
    Console.printf("\nПрошивка: %s (сборка %s), контракт %u.%u\n", FW_VERSION_STR, FW_VERSION_FULL,
                  static_cast<unsigned>((CFG_CONTRACT_VERSION >> 8) & 0xFF),
                  static_cast<unsigned>(CFG_CONTRACT_VERSION & 0xFF));

    Console.println("\nЗапись (однократно при производстве):");
    Console.println("  set <изделие> <плата> <механика> [PIN]   например: set 801 0.1 1.1");
    Console.println("  pin <PIN>                                только PIN (пока не задан - без unlock)");
    Console.println("  unlock                                   разрешить перезапись (на одну запись)");
    Console.println("  profiles                                 таблица ролей (профилей) этой прошивки");
    Console.println("После записи устройство перезагрузится, чтобы применить профиль.");
    printEngineeringSubmenuNavigation();
    Console.print("> ");
}

static void printHardwareMenu() {
    const VariantBinding* b = platformGetBinding();
    const bool configurable = (b == nullptr) || b->modules_configurable;

    Console.println("\n=== НАСТРОЙКИ ЖЕЛЕЗА ===\n");
    Console.println("Тип часов и разводка выходов задаются профилем изделия (меню 1 - Идентичность).");

    Console.print("\n╔═══════════════════════════════════════════════════════");
    Console.print("\n║                ТЕКУЩИЕ ПАРАМЕТРЫ ЖЕЛЕЗА");
    Console.print("\n╠═══════════════════════════════════════════════════════");
    Console.printf("\n║ Профиль: %s", b ? b->profile : "не найден (безопасный режим)");
    Console.printf("\n║ Тип часов: %s", getClockTypeName(config.clock_type));
    Console.printf("\n║ Разрядов: %d", config.clock_digits);
    if (config.clock_type == CLOCK_TYPE_NIXIE && config.clock_digits == 6) {
        Console.printf("\n║ Режим Nix 6: %s", getNix6OutputModeName(config.nix6_output_mode));
    }
    Console.printf("\n║ Аудио/будильник: %s", config.audio_module_enabled ? "Есть" : "Нет");
    Console.printf("\n║ IR датчик движения: %s", config.ir_sensor_enabled ? "Есть" : "Нет");
    Console.printf("\n║ Управление: %s", getUiControlModeName(config.ui_control_mode));
    const bool nixieClockType = (config.clock_type == CLOCK_TYPE_NIXIE ||
                                 config.clock_type == CLOCK_TYPE_NIXIE_HAND);
    if (nixieClockType) {
        if (config.soft_transition_ms > 0) {
            Console.printf("\n║ Мягкая смена цифр: %u мс", static_cast<unsigned>(config.soft_transition_ms));
        } else {
            Console.print("\n║ Мягкая смена цифр: выкл (мгновенно)");
        }
    } else {
        Console.printf("\n║ Мягкая смена цифр: Недоступно");
    }
    Console.print("\n╚═══════════════════════════════════════════════════════\n\n");

    if (configurable) {
        Console.println("Набор модулей (макет - модули подключаются по факту сборки):");
        Console.println("1  audio <1/0>   - Наличие аудиоподсистемы (I2S/SD) и всех ф-й звука");
        Console.println("2  <1/2/3>       - button / enc / enc+button");
        Console.println("3  IR <1/0>      - Наличие датчика движения");
    } else {
        Console.println("Набор модулей задан платой (профиль) и не меняется.");
    }
    Console.println("4  Light sens cal- Калибровка датчика освещения");
    Console.println("5  <0..600>      - мягкая смена цифр, мс (0 - мгновенно), например: 5 150");
    printEngineeringSubmenuNavigation();
    Console.print("> ");
}

static void printTestingMenu() {
    Console.println("\n=== ТЕСТИРОВАНИЕ ===\n");
    Console.println("1  Воспроизведение звука. Источник: microSD");
    Console.println("2  Воспроизведение звука. Источник: внутренняя память");
    Console.println("3  Воспроизведение тонального звука (880Hz)");
    Console.println("4  Остановить воспроизведение");
    printEngineeringSubmenuNavigation();
    Console.print("> ");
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


    Console.print("\n╔═══════════════════════════════════════════════════════");
    Console.print("\n║                 ТЕКУЩИЕ ДАННЫЕ");
    Console.print("\n╠═══════════════════════════════════════════════════════");
    Console.printf("\n║  Количество включений: %lu", static_cast<unsigned long>(runtimeCounterGetBootCount()));
    Console.printf("\n║  Наработка: %s (ЧЧ:ММ)", totalHm);
    Console.printf("\n║  Дата последнего сервиса: %s", lastServiceDate);
    Console.printf("\n║  Наработка при посл. сервисе: %s (ЧЧ:ММ)", serviceHm);
    Console.print("\n╚═══════════════════════════════════════════════════════\n");

    Console.println("\n1  Провести сервис");
    Console.println("2  Сбросить все счётчики");
    Console.println("3  Выход без изменений");
    printEngineeringSubmenuNavigation();
    Console.print("> ");
}

// Таблица ролей (профилей), которые знает эта прошивка — из единого списка FW_PROFILES.
static void printProfilesTable() {
    const DeviceIdentity& id = identityGet();
    const VariantBinding* cur = platformGetBinding();
    Console.println("\n=== ПРОФИЛИ (РОЛИ) ЭТОЙ ПРОШИВКИ ===");
    Console.println("  Профиль    Изделие  Плата  Индикатор        Вывод Nix6                 Модули");
#define FW_PRINT_PROFILE(name, pid, hw, type, digits, nix6, cfg, audio, ir, ui)                     \
    {                                                                                              \
        char hwText[16];                                                                           \
        identityFormatHw(hw, hwText, sizeof(hwText));                                              \
        const bool isCurrent = cur && strcmp(cur->profile, name) == 0;                             \
        Console.printf("%s %-10s %03u      %-6s %-6s x%-2u     %-26s %s\n", isCurrent ? "*" : " ",   \
                      name, static_cast<unsigned>(pid), hwText, platformClockTypeName(type),       \
                      static_cast<unsigned>(digits), getNix6OutputModeName(nix6),                  \
                      (cfg) ? "настраиваются (макет)" : "по профилю");                             \
    }
    FW_PROFILES(FW_PRINT_PROFILE)
#undef FW_PRINT_PROFILE
    char hw[16];
    identityFormatHw(id.hw_revision, hw, sizeof(hw));
    Console.printf("\n* — текущий. Устройство: изделие %03u, плата %s%s\n",
                  static_cast<unsigned>(id.product_id), hw,
                  cur ? "" : " — нет подходящего профиля (безопасный режим)");
    // Служебное: то, что убрано с карточки «Изделие» в вебе
    const char* name = platformProductName(id.product_id);
    Console.printf("Изделие: %03u%s%s\n", static_cast<unsigned>(id.product_id), name ? " — " : "", name ? name : "");
    Console.printf("Профиль: %s; идентичность: %s\n", cur ? cur->profile : "нет", identityStateName(identityState()));
    Console.printf("Сборка: %s; контракт %u.%u\n", FW_VERSION_FULL,
                   static_cast<unsigned>((CFG_CONTRACT_VERSION >> 8) & 0xFF), static_cast<unsigned>(CFG_CONTRACT_VERSION & 0xFF));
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
        Console.print("> ");
        return true;
    }

    if (lower.equals("unlock")) {
        identityUnlock();
        Console.println("\n[ID] Перезапись разрешена на одну команду set");
        Console.print("> ");
        return true;
    }

    if (lower.startsWith("pin ")) {
        String pin = cmd.substring(4);
        pin.trim();
        pin.toUpperCase();
        if (pin.length() == 0 || !identityValidateSerial(pin)) {
            Console.println("\n[ID] Ошибка: PIN - символы 0-9 и A-Z без I, O, Q (SERIAL_NUMBERS 1)");
            Console.print("> ");
            return true;
        }
        if (identityWriteSerial(pin.c_str())) {
            Console.printf("\n[ID] PIN записан: %s\n", identityGet().unit_serial);
        } else {
            Console.println("\n[ID] PIN не записан");
        }
        Console.print("> ");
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
            Console.println("\n[ID] Ошибка формата. Пример: set 801 0.1 1.1 [PIN]");
            Console.print("> ");
            return true;
        }
        String pin = (n == 4) ? args[3] : String("");
        pin.toUpperCase();
        if (!identityValidateSerial(pin)) {
            Console.println("\n[ID] Ошибка: PIN - символы 0-9 и A-Z без I, O, Q (SERIAL_NUMBERS 1)");
            Console.print("> ");
            return true;
        }
        strlcpy(id.unit_serial, pin.c_str(), sizeof(id.unit_serial));
        id.crypto_scheme = CFG_CRYPTO_SCHEME_DEFAULT;

        if (!identityWrite(id)) {
            Console.println("\n[ID] Запись отклонена (идентичность уже записана - нужен unlock) или ошибка NVS");
            Console.print("> ");
            return true;
        }
        Console.println("\n[ID] Идентичность записана. Перезагрузка для применения профиля...");
        configFlush();
        (void)runtimeCounterSaveNow();
        delay(300);
        otaConfirmIfPending();   // плановая перезагрузка: эта прошивка рабочая
        ESP.restart();
        return true;
    }

    Console.println("Неизвестная команда. Введите 'help' для списка");
    Console.print("> ");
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
            Console.println("\n[HW] Набор модулей задан платой (профиль) и не меняется");
            Console.print("> ");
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
        Console.println("\n[HW] Аудио/будильник: ВКЛЮЧЕНО");
        Console.print("> ");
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
        Console.println("\n[HW] Аудио/будильник: ОТКЛЮЧЕНО");
        Console.print("> ");
        return true;
    }

    if (cmd.equals("2 1") || cmd.equals("button")) {
        config.ui_control_mode = UI_CONTROL_BUTTON_ONLY;
        saveConfig();
        Console.println("\n[HW] Управление: КНОПКА");
        Console.print("> ");
        return true;
    }

    if (cmd.equals("2 2") || cmd.equals("enc")) {
        config.ui_control_mode = UI_CONTROL_ENCODER_ONLY;
        saveConfig();
        Console.println("\n[HW] Управление: ЭНКОДЕР");
        Console.print("> ");
        return true;
    }

    if (cmd.equals("2 3") || cmd.equals("enc+button")) {
        config.ui_control_mode = UI_CONTROL_ENCODER_BUTTON;
        saveConfig();
        Console.println("\n[HW] Управление: ЭНКОДЕР + КНОПКА");
        Console.print("> ");
        return true;
    }

    if (cmd.equals("3 1") || cmd.equals("ir 1")) {
        config.ir_sensor_enabled = true;
        saveConfig();
        Console.println("\n[HW] IR датчик движения: ВКЛЮЧЕНО");
        Console.print("> ");
        return true;
    }

    if (cmd.equals("3 0") || cmd.equals("ir 0")) {
        config.ir_sensor_enabled = false;
        saveConfig();
        Console.println("\n[HW] IR датчик движения: ОТКЛЮЧЕНО");
        Console.print("> ");
        return true;
    }

    if (cmd.equals("4") || cmd.equals("light sens cal")) {
        Console.println("\n[HW] Калибровка датчика освещения: -=В разработке=-");
        Console.print("> ");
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
            Console.printf("\n[DISP][FX] Ошибка: укажите 0..%d мс, например: 5 150\n", NIXIE6_TRANSITION_MAX_MS);
            Console.print("> ");
            return true;
        }

        const bool nixieClockType = (config.clock_type == CLOCK_TYPE_NIXIE ||
                                     config.clock_type == CLOCK_TYPE_NIXIE_HAND);
        if (ms > 0 && !nixieClockType) {
            Console.println("\n[DISP][FX] Опция доступна только для часов Nixie");
            Console.print("> ");
            return true;
        }

        config.soft_transition_ms = static_cast<uint16_t>(ms);
        nixie6SetTransitionDurationMs(config.soft_transition_ms);
        saveConfig();
        if (ms == 0) {
            Console.println("\n[DISP][FX] Мягкая смена цифр: выкл (мгновенно)");
        } else {
            Console.printf("\n[DISP][FX] Мягкая смена цифр: %ld мс\n", ms);
        }
        Console.print("> ");
        return true;
    }

    Console.println("Неизвестная команда. Введите 'help' для списка");
    Console.print("> ");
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
        Console.print("\n> ");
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

        Console.print("\n> ");
    };

    if (cmd.equals("1") || cmd.equals("sound sd")) {
        if (!platformGetCapabilities().sound_enabled) {
            Console.println("\n[TEST] Аудиоподсистема отключена в инженерном меню");
            Console.print("> ");
            return true;
        }

        if (!audioTaskIsRunning()) {
            audioTaskStart();
        }

        AudioStartStatus st = audioPlayFromSdTest();
        if (st == AudioStartStatus::Queued) {
            Console.println("\n[TEST] Запущено воспроизведение с microSD");
            printPromptAfterAudioKick();
        } else if (st == AudioStartStatus::ErrorSdCardUnavailable) {
            Console.println("\n[AUDIO] Ошибка: microSD карта не найдена либо повреждена");
            Console.print("> ");
        } else if (st == AudioStartStatus::ErrorSdAudioNotFound) {
            Console.println("\n[AUDIO] Ошибка: аудиофайлы на microSD карте не найдены");
            Console.print("> ");
        } else {
            Console.printf("\n[AUDIO] Ошибка запуска теста microSD: %s\n", audioStartStatusName(st));
            Console.print("> ");
        }
        return true;
    }

    if (cmd.equals("2") || cmd.equals("sound flash")) {
        if (!platformGetCapabilities().sound_enabled) {
            Console.println("\n[TEST] Аудиоподсистема отключена в инженерном меню");
            Console.print("> ");
            return true;
        }

        if (!audioTaskIsRunning()) {
            audioTaskStart();
        }

        AudioStartStatus st = audioPlayFromFlashTest();
        if (st == AudioStartStatus::Queued) {
            Console.print("\n[TEST] Запущено воспроизведение из внутренней памяти");
            printPromptAfterAudioKick();
        } else if (st == AudioStartStatus::ErrorFlashFsUnavailable) {
            Console.print("\n[AUDIO] Ошибка: внутренняя память недоступна либо повреждена");
            Console.print("> ");
        } else if (st == AudioStartStatus::ErrorFlashFileNotFound) {
            Console.print("\n[AUDIO] Ошибка: аудиофайл во внутренней памяти не найден");
            Console.print("> ");
        } else {
            Console.printf("\n[AUDIO] Ошибка запуска теста внутренней памяти: %s\n", audioStartStatusName(st));
            Console.print("> ");
        }
        return true;
    }

    if (cmd.equals("3") || cmd.equals("sound tone")) {
        if (!platformGetCapabilities().sound_enabled) {
            Console.println("\n[TEST] Аудиоподсистема отключена в инженерном меню");
            Console.print("> ");
            return true;
        }

        if (!audioTaskIsRunning()) {
            audioTaskStart();
        }

        if (audioPlayTestTone()) {
            Console.println("\n[TEST] Запущен тональный тест: 880Hz");
            waitToneCompletionAndPrintPrompt();
        } else {
            Console.println("\n[AUDIO] Ошибка: не удалось отправить команду тонального теста");
            Console.print("> ");
        }
        return true;
    }

    if (cmd.equals("4") || cmd.equals("stop")) {
        if (audioTaskIsRunning() && audioIsPlaying()) {
            audioStopPlayback();
            Console.println("\n[TEST] Команда остановки звука отправлена");
        } else {
            Console.println("\n[TEST] Воспроизведение не активно");
        }
        Console.print("> ");
        return true;
    }

    Console.println("Неизвестная команда. Введите 'help' для списка");
    Console.print("> ");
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
            Console.println("\n[COUNTERS] Ошибка: текущая дата неизвестна (время не установлено) - сервис не отмечен.");
            printCountersMenu();
            return true;
        }
        if (runtimeCounterMarkService(ymd)) {
            Console.println("\n[COUNTERS] Сервис отмечен.");
        } else {
            Console.println("\n[COUNTERS] Ошибка: не удалось сохранить отметку сервиса.");
        }
        printCountersMenu();
        return true;
    }

    if (cmd.equals("2") || cmd.equals("reset")) {
        if (runtimeCounterResetAll()) {
            Console.println("\n[COUNTERS] Все счётчики сброшены.");
        } else {
            Console.println("\n[COUNTERS] Ошибка: не удалось сбросить счётчики.");
        }
        printCountersMenu();
        return true;
    }

    if (cmd.equals("3") || cmd.equals("exit")) {
        engineeringSubMenu = ENG_SUBMENU_NONE;
        printEngineeringMenu();
        return true;
    }

    Console.println("Неизвестная команда. Введите 'help' для списка");
    Console.print("> ");
    return true;
}

// Однократный ввод идентичности из веба (на собранном изделии, без кабеля): пока не записана.
// Перезапись — только по кабелю (unlock в инженерном меню): из веба записанное не меняется.
// Символ PIN -> число (SERIAL_NUMBERS §1: 0-9, затем A..Z без I, O, Q); -1 — недопустимый
static int pinCharValue(char c) {
    static const char kAlphabet[] = "0123456789ABCDEFGHJKLMNPRSTUVWXYZ";
    for (int i = 0; kAlphabet[i]; ++i) if (kAlphabet[i] == c) return i;
    return -1;
}

// Идентичность серийного изделия из PIN (SERIAL_NUMBERS §2: PPP M C E S Y Mo D N [-opt]):
// изделие = PPP, механика = M.C, мажор платы = E; минор платы в PIN не кодируется — берётся
// из поля «плата» или из профиля прошивки с этим мажором.
static bool identityFromPin(const String& pinIn, const String& boardIn, DeviceIdentity& id, String& why) {
    String pin = pinIn;
    pin.toUpperCase();
    const int dash = pin.indexOf('-');
    const String core = dash < 0 ? pin : pin.substring(0, dash);
    if (!identityValidateSerial(pin) || core.length() < 11) { why = "PIN: формат PPP M C E S Y Mo D N, символы 0-9 и A-Z без I, O, Q"; return false; }
    for (int i = 0; i < 3; ++i) if (!isDigit(core[i])) { why = "PIN: код изделия — три цифры"; return false; }
    const int M = pinCharValue(core[3]), C = pinCharValue(core[4]), E = pinCharValue(core[5]);
    const int Mo = pinCharValue(core[8]), D = pinCharValue(core[9]);
    if (M < 0 || C < 0 || E < 0 || M > 15 || C > 15 || E > 15) { why = "PIN: модель, версия и плата — до F"; return false; }
    if (Mo < 1 || Mo > 12 || D < 1 || D > 31) { why = "PIN: неверная дата (месяц 1-C, день 1-Y)"; return false; }
    if (E == 0) { why = "PIN: плата 0 — электроники нет; макеты пишутся по кабелю (set)"; return false; }
    id.product_id = static_cast<uint16_t>(core.substring(0, 3).toInt());
    id.mech_revision = static_cast<uint16_t>((M << 12) | (C << 8));
    if (boardIn.length()) {
        if (!identityParseRevision(boardIn, id.hw_revision)) { why = "плата: формат x.y[.z][-n], например 1.2"; return false; }
        if ((id.hw_revision >> 12) != E) { why = "плата " + boardIn + " не совпадает с мажором платы в PIN (" + String(E) + ")"; return false; }
    } else {
        id.hw_revision = platformHwForMajor(id.product_id, static_cast<uint8_t>(E));
        if (id.hw_revision == 0xFFFF) { why = "в прошивке нет профиля под плату " + String(E) + ".x — укажите плату"; return false; }
    }
    if (!platformFindProfile(id.product_id, id.hw_revision)) {
        why = "эта прошивка не знает изделие " + core.substring(0, 3) + " с такой платой — проверьте PIN и плату";
        return false;
    }
    strlcpy(id.unit_serial, pin.c_str(), sizeof(id.unit_serial));
    id.crypto_scheme = CFG_CRYPTO_SCHEME_DEFAULT;
    return true;
}

static void serviceIdentityCommand(String a) {
    if (identityIsUnlocked()) {
        Console.println("ERR сейчас открыта перезапись по кабелю (unlock) — закончите её там");
        return;
    }
    if (a.startsWith("pin ")) {
        String pin = a.substring(4);
        pin.trim();
        pin.toUpperCase();
        if (identityGet().unit_serial[0] != '\0') {
            Console.println("ERR PIN уже записан — изменить можно только по кабелю");
            return;
        }
        if (pin.length() == 0 || !identityValidateSerial(pin)) {
            Console.println("ERR PIN: символы 0-9 и A-Z без I, O, Q");
            return;
        }
        Console.println(identityWriteSerial(pin.c_str()) ? "[ID] PIN записан" : "ERR PIN не записан");
        return;
    }
    if (a.startsWith("pinset ")) {
        if (identityState() != IDENTITY_UNPROVISIONED) {
            Console.println("ERR идентичность уже записана — изменить можно только по кабелю");
            return;
        }
        String rest = a.substring(7);
        rest.trim();
        const int sp = rest.indexOf(' ');
        const String pin = sp < 0 ? rest : rest.substring(0, sp);
        String board = sp < 0 ? String("") : rest.substring(sp + 1);
        board.trim();
        DeviceIdentity id = identityGet();
        String why;
        if (!identityFromPin(pin, board, id, why)) {
            Console.println("ERR " + why);
            return;
        }
        if (!identityWrite(id)) {
            Console.println("[ERR] запись идентичности в NVS не удалась");
            Console.println("ERR запись не удалась (NVS)");
            return;
        }
        char hw[16], mech[16];
        identityFormatHw(id.hw_revision, hw, sizeof(hw));
        identityFormatMech(id.mech_revision, mech, sizeof(mech));
        configFlush();
        (void)runtimeCounterSaveNow();
        Console.printf("[ID] Записано: изделие %u, плата %s, механика %s, PIN %s. Перезагрузка…\n",
                       static_cast<unsigned>(id.product_id), hw, mech, id.unit_serial);
        webRequestRestart(1500);
        return;
    }
    if (a.startsWith("set ")) {
        if (identityState() != IDENTITY_UNPROVISIONED) {
            Console.println("ERR идентичность уже записана — изменить можно только по кабелю");
            return;
        }
        String args[4];
        int n = 0;
        String rest = a.substring(4);
        rest.trim();
        while (rest.length() > 0 && n < 4) {
            const int sp = rest.indexOf(' ');
            args[n++] = (sp < 0) ? rest : rest.substring(0, sp);
            rest = (sp < 0) ? String("") : rest.substring(sp + 1);
            rest.trim();
        }
        DeviceIdentity id = identityGet();
        String pin = (n == 4) ? args[3] : String("");
        pin.toUpperCase();
        if (n < 3 || rest.length() > 0 ||
            !identityParseProductId(args[0], id.product_id) ||
            !identityParseRevision(args[1], id.hw_revision) ||
            !identityParseRevision(args[2], id.mech_revision) || !identityValidateSerial(pin)) {
            Console.println("ERR формат: изделие плата механика [PIN], например 801 0.1 1.1 A7K2");
            return;
        }
        strlcpy(id.unit_serial, pin.c_str(), sizeof(id.unit_serial));
        id.crypto_scheme = CFG_CRYPTO_SCHEME_DEFAULT;
        if (!identityWrite(id)) {
            Console.println("[ERR] запись идентичности в NVS не удалась");
            Console.println("ERR запись не удалась (NVS)");
            return;
        }
        configFlush();
        (void)runtimeCounterSaveNow();
        Console.println("[ID] Идентичность записана. Перезагрузка для применения профиля…");
        webRequestRestart(1500);   // после ответа веба
        return;
    }
    Console.println("ERR svc id pinset <PIN> [плата] | svc id pin <PIN>");
}

bool engineeringServiceCommand(const String& lowerCmd) {
    if (!lowerCmd.startsWith("svc ")) return false;
    String a = lowerCmd.substring(4);
    a.trim();
    if (a.startsWith("id ")) { serviceIdentityCommand(a.substring(3)); return true; }
    // модули макета
    if (a == "audio 1" || a == "audio 0") { handleHardwareMenu(String("1 ") + a.substring(6)); return true; }
    if (a == "ui 1" || a == "ui 2" || a == "ui 3") { handleHardwareMenu(String("2 ") + a.substring(3)); return true; }
    if (a == "ir 1" || a == "ir 0") { handleHardwareMenu(String("3 ") + a.substring(3)); return true; }
    if (a == "light 1" || a == "light 0") {
        config.light_sensor_module = a.endsWith("1") ? 1 : 0;
        if (!config.light_sensor_module) config.brightness_control_enabled = false;   // без датчика автояркости нет
        saveConfig();
        Console.println(config.light_sensor_module ? "[HW] Датчик света: ЕСТЬ" : "[HW] Датчик света: НЕТ");
        return true;
    }
    if (ledStripServiceCommand(a)) return true;
    // тест звука
    if (a == "test sd") { handleTestingMenu("1"); return true; }
    if (a == "test flash") { handleTestingMenu("2"); return true; }
    if (a == "test tone") { handleTestingMenu("3"); return true; }
    if (a == "test stop") { handleTestingMenu("4"); return true; }
    // сервис и моточасы
    if (a == "service") { handleCountersMenu("1"); return true; }
    if (a == "counters reset") { handleCountersMenu("2"); return true; }
    // замена ламп: обнулить наработку ламп (моточасы не трогаются)
    if (a == "lamps reset") {
        const uint32_t ymd = getCurrentLocalDateYmd();
        if (lampCounterReset(ymd)) {
            Console.println(ymd ? "[LAMPS] Замена ламп отмечена" : "[LAMPS] Замена ламп отмечена (дата неизвестна — время не установлено)");
        } else {
            Console.println("[ERR] счётчик ламп: запись не удалась");
            Console.println("ERR не удалось сохранить");
        }
        return true;
    }
    // таблица ролей (только чтение)
    if (a == "profiles") { printProfilesTable(); return true; }
    // сброс настроек к заводским (идентичность и моточасы не затрагиваются)
    if (a == "default") {
        setDefaultConfig();
        Console.println("\n[SVC] Настройки сброшены к заводским");
        return true;
    }
    // пароль раздела «Сервис» (только по кабелю): svc pass <пароль> / svc pass — убрать
    if (a == "pass" || a.startsWith("pass ")) {
        String pw = a.length() > 5 ? a.substring(5) : String("");
        pw.trim();
        if (pw.length() >= sizeof(config.service_password)) {
            Console.printf("\nERR пароль до %u символов\n", static_cast<unsigned>(sizeof(config.service_password) - 1));
            return true;
        }
        strlcpy(config.service_password, pw.c_str(), sizeof(config.service_password));
        saveConfig();
        Console.println(pw.length() ? "\n[SVC] Пароль сервиса задан" : "\n[SVC] Пароль сервиса убран (раздел открыт)");
        return true;
    }
    Console.println("\nERR svc: audio 0|1, ui 1|2|3, ir 0|1, light 0|1, rgb 0|1, test sd|flash|tone|stop, service, counters reset, profiles, default, pass");
    return true;
}

void enterEngineeringMenu() {
    inMenuMode = true;
    printEnabled = false;
    currentMenuState = MENU_ENGINEERING;

    // Автоматически открываем OTA окно на 1 час только при наличии WiFi.
    if (!otaIsEnabled()) {
        if (!otaEnable(3600UL * 1000UL)) {
            Console.println("\n[OTA] Нет соединения по WiFi, инженерное меню открывается без OTA-окна.");
        }
    }

    printEngineeringMenu();
}

void printEngineeringMenu() {
    Console.println("\n\n=== ИНЖЕНЕРНОЕ МЕНЮ ===");
    Console.println();
    Console.println("1  Идентичность устройства (изделие, плата, механика, PIN)");
    Console.println("2  Настройки железа");
    Console.println("3  Тестирование");
    Console.println("4  Сервис и наработка");
    printMappingMenuCommands();
    Console.print("> ");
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
        Console.println("Неизвестная команда. Введите 'help' для списка");
    }

    Console.print("> ");
}
