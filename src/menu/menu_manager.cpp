#include "console_io.h"
#include "menu/menu_manager.h"
#include "config.h"
#include "time_utils.h"
#include "timezone_manager.h"
#include "hardware.h"
#include "alarm_handler.h"
#include "platform_profile.h"
#include <Arduino.h> 

extern bool printEnabled;

MenuState currentMenuState = MENU_MAIN;
bool inMenuMode = false;

// Прототипы вспомогательных функций
// printTimezoneInfo и listAvailableTimezones теперь в timezone_manager.h
void enableAutoTimezone();
void disableAutoTimezone();
void enableAutoSync();
void disableAutoSync();

static bool isAlarmFeatureEnabled() {
    return platformGetCapabilities().alarm_enabled;
}

static bool isNixClockForUserMenu() {
    return (config.clock_type == CLOCK_TYPE_NIXIE || config.clock_type == CLOCK_TYPE_NIXIE_HAND);
}

static void onTimezoneActivated() {
    config.time_config.automatic_localtime = true;
    config.time_config.auto_sync_enabled = true;
    saveConfig();
    Console.print("\n[TZ] Автоопределение часового пояса ВКЛЮЧЕНО");
    Console.print("\n[SYNC] Автосинхронизация ВКЛЮЧЕНА");
    syncTimeAsync();
}

// ======================= УПРАВЛЕНИЕ РЕЖИМОМ МЕНЮ =======================

void enterMenuMode() {
    
    // ======================= ГЛАВНОЕ МЕНЮ (уровень 1) =======================

    inMenuMode = true;
    printEnabled = false;  // Останавливаем авто-вывод времени
    Console.println("\n====================");
    Console.println("ВНИМАНИЕ!");
    Console.println("Устройство в режиме настройки.");
    Console.println("Вывод времени в терминал остановлен.");
    Console.println("Для выхода введите 'o'.");

    Console.println("\nВыбор подменю 1-6:");
    Console.println("\n1  Настройки времени и часовых поясов");
    Console.println("2  Управление будильниками");
    Console.println("3  Звук и дисплей");
    Console.println("4  Настройки WI-FI и NTP");
    Console.println("5  Информация о системе");
    Console.println("6  Конфигурация");
    Console.println();
}

void exitMenuMode() {
    inMenuMode = false;
    printEnabled = true;   // Возобновляем авто-вывод
    currentMenuState = MENU_MAIN;
    Console.println("\n=== ВЫХОД ИЗ МЕНЮ ===");
}

bool isInMenuMode() {
    return inMenuMode;
}

// ======================= ГЛАВНОЕ МЕНЮ (уровень 1) =======================

void handleMainMenu(String command) {
    if (command.equals("1")) {
        currentMenuState = MENU_TIME;
        printTimeMenu();
    }
    else if (command.equals("2")) {
        if (!isAlarmFeatureEnabled()) {
            Console.println("Устройство не оборудовано функциями аудио");
            return;
        }

        currentMenuState = MENU_ALARMS;
        printAlarmMenu();
    }
    else if (command.equals("3")) {
        currentMenuState = MENU_DISPLAY;
        printDisplayMenu();
    }
    else if (command.equals("4")) {
        currentMenuState = MENU_WIFI;
        printWifiMenu();
    }
    else if (command.equals("5")) {
        currentMenuState = MENU_INFO;
        printInfoMenu();
    }
    else if (command.equals("6")) {
        currentMenuState = MENU_CONFIG;
        printConfigMenu();
    }
    else if (command.equals("7") || command.equals("out") || command.equals("exit")|| command.equals("o")) {
        exitMenuMode();
    }
    else if (command.equals("help") || command.equals("?")) {
        enterMenuMode();
    }
    else if (command.equals("time") || command.equals("t")) {
        // Даже в меню можно посмотреть время
        printTime();
    }
    else {
        Console.println("Неизвестная команда. Введите 'help' для списка");
    }
}

// ======================= МЕНЮ ВРЕМЕНИ (уровень 2) =======================

void printTimeMenu() {
    Console.println("\n=== НАСТРОЙКИ ВРЕМЕНИ И ЧАСОВЫХ ПОЯСОВ ===");
    
    printTimezoneInfo();
    
    Console.println("\nУстановки времени:");
    Console.println("  time / t                   - Текущее время (UTC и локальное)");
    Console.println("  sync                       - Синхронизировать с NTP");
    Console.println("  set UTC T / sut HH:MM:SS   - Установить UTC время");
    Console.println("  set UTC D / sud DD.MM.YY   - Установить UTC дату");
    Console.println("  set local T / slt HH:MM:SS - Установить локальное время");
    Console.println("  set local D / sld DD.MM.YY - Установить локальную дату");
    
    Console.println("\nАвтоматическая синхронизация времени по UTC:");
    Console.println("  auto sync en / ase   - Включить автосинхронизацию");
    Console.println("  auto sync dis / asd - Отключить автосинхронизацию");
    
    Console.println("\nЧасовые пояса:");
    
    Console.println("  tz list / tzl      - Выбор доступных поясов (пресеты и именованные зоны)");
    Console.println("  tz auto / tza      - Автоматическое определение пояса");
    Console.println("  tz manual / tzm    - Отключить автоопределение");
    Console.println("  tz check / tzc     - Сравнить правила DST (ezTime vs таблица)");
    Console.println("  tz set <Region/City> - Выбрать зону по имени (без списка)");
    Console.println("  tz presets         - Список зон (по строке на зону)");
    Console.println("  tz offset <ч> [dst <доб> [правила]] - Ручная зона без диалога, напр.: tz offset +2 dst 1");

    printMappingMenuCommands();  //Управление меню
}

bool handleCommonMenuCommands(const String &command, void (*printMenu)()) {
    if (command.equals("menu") || command.equals("m")) {
        // Переход в главное меню
        currentMenuState = MENU_MAIN;
        enterMenuMode();
        return true;
    }
    else if (command.equals("back") || command.equals("b")) {
        // Универсальный возврат на уровень выше (в текущей архитектуре — в главное меню)
        currentMenuState = MENU_MAIN;
        enterMenuMode();
        return true;
    }
    else if (command.equals("out") || command.equals("exit") || command.equals("o")) {
        exitMenuMode();
        return true;
    }
    else if (command.equals("help") || command.equals("?")) {
        if (printMenu) printMenu();
        return true;
    }
    return false;
}

// ======================= ОБРАБОТКА ЧАСОВЫХ ПОЯСОВ =======================

// Единственный источник данных по часовым поясам — таблица TIMEZONE_PRESETS[]
// в timezone_manager.cpp. Здесь она НЕ дублируется: выбор зоны идёт через
// listAvailableTimezones() / getPresetByIndex() / setTimezone(), а ручное
// смещение — через setupManualOffset().

// State for interactive timezone listing
static int tz_list_state = 0; // 0 = normal, 1 = режим выбора зоны из списка

void handleTimeMenu(String command) {
    if (handleCommonMenuCommands(command, printTimeMenu)) { tz_list_state = 0; return; }
    else if (command.equals("time") || command.equals("t")) {
        printTime();
    }
    else if (command.equals("sync")) {
        syncTimeAsync(true);
    }
    // Команды установки UTC времени и даты
    else if (command.startsWith("set UTC T ") || command.startsWith("SUT ") || command.startsWith("sut ") || command.startsWith("set utc t ")) {
        String timeStr = (command.startsWith("set UTC T ") || command.startsWith("set utc t ")) ? command.substring(10) : command.substring(4);
        setManualTime(timeStr);
    }
    else if (command.startsWith("set UTC D ") || command.startsWith("SUD ") || command.startsWith("sud ") || command.startsWith("set utc d ")) {
        String dateStr = (command.startsWith("set UTC D ") || command.startsWith("set utc d ")) ? command.substring(10) : command.substring(4);
        setManualDate(dateStr);
    }
    // Команды установки локального времени и даты
    else if (command.startsWith("set local T ") || command.startsWith("set local t ") || command.startsWith("SLT ") || command.startsWith("slt ")) {
        String timeStr = (command.startsWith("set local T ") || command.startsWith("set local t ")) ? command.substring(12) : command.substring(4);
        setManualLocalTime(timeStr);
    }
    else if (command.startsWith("set local D ") || command.startsWith("set local d ") || command.startsWith("SLD ") || command.startsWith("sld ")) {
        String dateStr = (command.startsWith("set local D ") || command.startsWith("set local d ")) ? command.substring(12) : command.substring(4);
        setManualLocalDate(dateStr);
    }
    else {
        // If we're in an interactive timezone list mode, handle numeric or direct selections first
        if (tz_list_state == 1) {
            // Проверяем, является ли ввод числом
            bool isNum = true;
            for (size_t i = 0; i < command.length(); ++i) {
                if (!isDigit(command[i])) { 
                    isNum = false; 
                    break; 
                }
            }
            
            if (isNum && command.length() > 0) {
                int num = command.toInt();
                
                // Специальная обработка для номера 100 - ручная настройка
                if (num == 100) {
                    setupManualOffset();
                    return;
                }
                
                uint8_t count = getPresetsCount();
                
                if (num >= 1 && num <= count) {
                    // Получаем preset по индексу (индекс = номер - 1)
                    const TimezonePreset* preset = getPresetByIndex(num - 1);
                    if (preset) {
                        // Устанавливаем часовой пояс
                        if (setTimezone(preset->zone_name)) {
                            Console.printf("\n[TZ] Установлена зона: %s\n", preset->display_name);
                            onTimezoneActivated();
                        } else {
                            Console.printf("\n[TZ] Ошибка при установке зоны: %s\n", preset->zone_name);
                        }
                        tz_list_state = 0;
                        return;
                    }
                } else {
                    Console.printf("\nНеверный номер. Введите число от 1 до %d\n", count);
                    return;
                }
            }
            
            // Разрешаем ввод имени зоны напрямую (например, 'Europe/Warsaw')
            if (command.indexOf('/') >= 0 || command.equals("CET")) {
                if (setTimezone(command.c_str())) {
                    Console.printf("\n[TZ] Установлена зона: %s\n", command.c_str());
                    onTimezoneActivated();
                } else {
                    Console.printf("\n[TZ] Зона не найдена: %s\n", command.c_str());
                }
                tz_list_state = 0;
                return;
            }
        }

        // case-insensitive helpers and aliases
        String cmdLower = command;
        cmdLower.toLowerCase();

        if (cmdLower.equals("tz list") || cmdLower.equals("tzl")) {
            // Используем новую функцию из timezone_manager
            ::listAvailableTimezones();
            tz_list_state = 1;  // Активируем режим выбора зоны
            return;
        }
        // --- Без диалога (для веба и скриптов) ---
        // tz set <Region/City> — выбрать зону из таблицы
        if (cmdLower.startsWith("tz set ")) {
            String name = command.substring(7);
            name.trim();
            if (setTimezone(name.c_str())) {
                Console.printf("\n[TZ] Установлена зона: %s\n", name.c_str());
                onTimezoneActivated();
            } else {
                Console.printf("\nERR зона не найдена: %s\n", name.c_str());
            }
            tz_list_state = 0;
            return;
        }
        // tz presets — список зон одной строкой на зону (TZ <№> <имя> <std> <dst> <название>)
        if (cmdLower.equals("tz presets")) {
            printTimezonePresetsMachine();
            tz_list_state = 0;
            return;
        }
        // tz offset <std> [dst <добавка> [eu | <8 чисел правил>]]
        //   tz offset +3              — UTC+3 без летнего времени
        //   tz offset +2 dst 1        — UTC+2, летом +1, европейские правила
        //   tz offset +2 dst 1 3 5 0 2 10 5 0 3 — свои правила (мес нед день час ×2)
        if (cmdLower.startsWith("tz offset ")) {
            String args = cmdLower.substring(10);
            args.trim();
            long v[12]; int n = 0; bool dst = false; int dstAt = -1;
            while (args.length() && n < 12) {
                const int sp = args.indexOf(' ');
                String tok = sp < 0 ? args : args.substring(0, sp);
                args = sp < 0 ? String("") : args.substring(sp + 1);
                args.trim();
                if (tok == "dst") { dst = true; dstAt = n; continue; }
                if (tok == "eu") continue;
                v[n++] = tok.toInt();
            }
            bool ok = n >= 1;
            int8_t stdOff = ok ? static_cast<int8_t>(v[0]) : 0;
            int8_t add = 0;
            uint8_t rules[8];
            const uint8_t* rp = nullptr;
            if (ok && dst) {
                ok = dstAt == 1 && n >= 2;
                if (ok) add = static_cast<int8_t>(v[1]);
                if (ok && n == 10) { for (int i = 0; i < 8; ++i) rules[i] = static_cast<uint8_t>(v[2 + i]); rp = rules; }
                else if (ok && n != 2) ok = false;
            } else if (ok && n != 1) {
                ok = false;
            }
            if (ok && setManualTimezone(stdOff, add, rp)) {
                Console.printf("\n[TZ] Ручная зона: UTC%+d%s\n", stdOff, add ? ", летнее время" : ", без летнего времени");
            } else {
                Console.println("\nERR формат: tz offset <-12..14> [dst <добавка> [мес нед день час мес нед день час]]");
            }
            tz_list_state = 0;
            return;
        }
        if (cmdLower.equals("tz auto") || cmdLower.equals("tza")) {
            enableAutoTimezone();
            tz_list_state = 0;
            return;
        }
        if (cmdLower.equals("tz manual") || cmdLower.equals("tzm")) {
            disableAutoTimezone();
            tz_list_state = 0;
            return;
        }
        if (cmdLower.equals("tz check") || cmdLower.equals("tzc")) {
            compareDSTRules();
            tz_list_state = 0;
            return;
        }
        if (cmdLower.equals("auto sync en") || cmdLower.equals("ase")) {
            enableAutoSync();
            return;
        }
        if (cmdLower.equals("auto sync dis") || cmdLower.equals("asd")) {
            disableAutoSync();
            return;
        }

        Console.println("Неизвестная команда. Введите 'help' для справки");
    }
}

// ======================= МЕНЮ ЗВУКА/БУДИЛЬНИКОВ (уровень 2) =======================

static uint8_t parseDaysMask(const String &input) {
    String s = input;
    s.trim();
    s.toLowerCase();

    if (s == "workdays" || s == "wd") return 0x1F; // Пн-Пт
    if (s == "weekends" || s == "we") return 0x60; // Сб-Вс
    if (s == "all") return 0x7F;

    String buf = s;
    buf.replace(',', ' ');

    uint8_t mask = 0;
    int start = 0;
    while (start < buf.length()) {
        while (start < buf.length() && buf[start] == ' ') start++;
        if (start >= buf.length()) break;
        int end = buf.indexOf(' ', start);
        if (end == -1) end = buf.length();
        String token = buf.substring(start, end);
        token.trim();
        int day = token.toInt();
        if (day >= 1 && day <= 7) {
            uint8_t bit = (day == 7) ? 6 : static_cast<uint8_t>(day - 1);
            mask |= (1 << bit);
        }
        start = end + 1;
    }

    return mask;
}

static bool containsDayDigits(const String &input) {
    for (size_t i = 0; i < input.length(); ++i) {
        if (input[i] >= '1' && input[i] <= '7') return true;
    }
    return false;
}

static bool isDaysKeyword(const String &input) {
    String s = input;
    s.trim();
    s.toLowerCase();
    return (s == "workdays" || s == "weekends" || s == "all" || s == "wd" || s == "we");
}

void printAlarmMenu() {
    Console.println("\n=== УПРАВЛЕНИЕ БУДИЛЬНИКАМИ ===");
    printAlarmStatus();

    Console.println("\n  ref / refresh - Обновление информации о будильниках\n");

    Console.println("\n  set al 1 [HH:MM] / sal1 [HH:MM] - время будильника 1");
    Console.println("  al 1 sound [num] / a1s [num] - номер мелодии для будильника 1");
    Console.println("  al 1 mode [once/daily] / a1m [o/d] - режим будильника 1 (один раз/ежедневно)");
    Console.println("  dis al 1 / da1 - отключить будильник 1");
    Console.println("\n  set al 2 [HH:MM] / sal2 [HH:MM] - время будильника 2");
    Console.println("  al 2 sound [num] / a2s [num] - номер мелодии для будильника 2");
    Console.println("  al 2 days [1,2,3...7] / a2d [1,2,3...7] - срабатывание буд. 2, начиная с Пн=1 по Вс=7");
    Console.println("  al 2 list [workdays|weekends|all] / a2l [...] - набор дней будильника 2 (по будням, выходным, все)");
    Console.println("  dis al 2 / da2 - отключить будильник 2");

    printMappingMenuCommands();
}

void handleAlarmMenu(String command) {
    if (!isAlarmFeatureEnabled()) {
        Console.println("Устройство не оборудовано функциями аудио");
        currentMenuState = MENU_MAIN;
        return;
    }

    if (handleCommonMenuCommands(command, printAlarmMenu)) return;
    else if (command.equalsIgnoreCase("al") || command.equals("status") ||
             command.equalsIgnoreCase("ref") || command.equalsIgnoreCase("refresh")) {
        printAlarmStatus();
    }
    else if (command.startsWith("sal1") || command.startsWith("sal2")) {
        int alarmNum = command.startsWith("sal1") ? 1 : 2;
        String timeStr = command.substring(4);
        timeStr.trim();
        if (timeStr.length() == 0) {
            Console.println("Нужно указать время в формате HH:MM");
        } else {
            if (!setAlarm(alarmNum, timeStr)) {
                Console.println("Неверный формат времени.");
            }
        }
    }
    else if (command.startsWith("a1s") || command.startsWith("a2s")) {
        int alarmNum = command.startsWith("a1s") ? 1 : 2;
        String numStr = command.substring(3);
        numStr.trim();
        if (numStr.length() == 0) {
            Console.println("Нужно указать номер мелодии");
        } else {
            int melody = numStr.toInt();
            if (melody <= 0) {
                Console.println("Неверный номер мелодии (минимум 1)");
            } else {
                setAlarmMelody(alarmNum, static_cast<uint8_t>(melody));
            }
        }
    }
    else if (command.startsWith("a1m")) {
        String modeStr = command.substring(3);
        modeStr.trim();
        modeStr.toLowerCase();
        if (modeStr == "once") {
            setAlarmOnceMode(1, true);
        } else if (modeStr == "daily") {
            setAlarmOnceMode(1, false);
        } else {
            Console.println("Нужно указать once или daily");
        }
    }
    else if (command.startsWith("a2d")) {
        String daysStr = command.substring(3);
        daysStr.trim();
        if (daysStr.length() == 0) {
            Console.println("Нужно указать дни в виде списка (1-7), например: 1,3,5,7");
        } else {
            uint8_t mask = parseDaysMask(daysStr);
            if (!containsDayDigits(daysStr)) {
                Console.println("Неверный формат. Используйте дни 1-7, например: 1,3,5,7");
            } else if (mask == 0) {
                Console.println("Список дней пуст. Укажите дни 1-7");
            } else {
                setAlarmDaysMask(2, mask);
            }
        }
    }
    else if (command.startsWith("a2l")) {
        String daysStr = command.substring(3);
        daysStr.trim();
        if (daysStr.length() == 0) {
            Console.println("Нужно указать: workdays, weekends или all");
        } else if (!isDaysKeyword(daysStr) && !containsDayDigits(daysStr)) {
            Console.println("Неверный формат. Используйте workdays/weekends/all или список 1-7");
        } else {
            uint8_t mask = parseDaysMask(daysStr);
            if (mask == 0) {
                Console.println("Список дней пуст. Укажите дни 1-7 или presets");
            } else {
                setAlarmDaysMask(2, mask);
            }
        }
    }
    else if (command.startsWith("da1") || command.startsWith("da2")) {
        int alarmNum = command.startsWith("da1") ? 1 : 2;
        if (!disableAlarm(alarmNum)) {
            Console.println("Не удалось отключить будильник");
        }
    }
    else if (command.startsWith("dis al ")) {
        String numStr = command.substring(7);
        numStr.trim();
        int alarmNum = numStr.toInt();
        if (alarmNum < 1 || alarmNum > 2) {
            Console.println("Неверный номер будильника (1 или 2)");
        } else {
            if (!disableAlarm(alarmNum)) {
                Console.println("Не удалось отключить будильник");
            }
        }
    }
    else if (command.startsWith("set al ")) {
        String args = command.substring(7);
        args.trim();
        int spaceIdx = args.indexOf(' ');
        if (spaceIdx == -1) {
            Console.println("Нужно указать номер будильника и время в формате HH:MM");
        }
        else {
            String numStr = args.substring(0, spaceIdx);
            String timeStr = args.substring(spaceIdx + 1);
            int alarmNum = numStr.toInt();
            timeStr.trim();
            if (alarmNum < 1 || alarmNum > 2) {
                Console.println("Неверный номер будильника (1 или 2)");
            }
            else {
                if (!setAlarm(alarmNum, timeStr)) {
                    Console.println("Неверный формат времени.");
                }
            }
        }
    }
    else if (command.startsWith("al ")) {
        String args = command.substring(3);
        args.trim();
        int spaceIdx = args.indexOf(' ');
        String numStr = (spaceIdx == -1) ? args : args.substring(0, spaceIdx);
        String action = (spaceIdx == -1) ? "" : args.substring(spaceIdx + 1);
        int alarmNum = numStr.toInt();
        if (alarmNum < 1 || alarmNum > 2) {
            Console.println("Неверный номер будильника (1 или 2)");
        }
        else {
            action.trim();
            if (action.startsWith("sound")) {
                String numStr2 = action.substring(5);
                numStr2.trim();
                if (numStr2.length() == 0) {
                    Console.println("Нужно указать номер мелодии");
                } else {
                    int melody = numStr2.toInt();
                    if (melody <= 0) {
                        Console.println("Неверный номер мелодии (минимум 1)");
                    } else {
                        setAlarmMelody(alarmNum, static_cast<uint8_t>(melody));
                    }
                }
            }
            else if (action.startsWith("mode")) {
                String modeStr = action.substring(4);
                modeStr.trim();
                modeStr.toLowerCase();
                if (alarmNum != 1) {
                    Console.println("Режим once/daily доступен только для будильника 1");
                } else if (modeStr == "once") {
                    setAlarmOnceMode(1, true);
                } else if (modeStr == "daily") {
                    setAlarmOnceMode(1, false);
                } else {
                    Console.println("Нужно указать once или daily");
                }
            }
            else if (action.startsWith("days")) {
                String daysStr = action.substring(4);
                daysStr.trim();
                if (alarmNum != 2) {
                    Console.println("Дни недели доступны только для будильника 2");
                } else if (daysStr.length() == 0) {
                    Console.println("Нужно указать дни в виде списка (1-7), например: 1,3,5,7");
                } else {
                    uint8_t mask = parseDaysMask(daysStr);
                    if (!containsDayDigits(daysStr)) {
                        Console.println("Неверный формат. Используйте дни 1-7, например: 1,3,5,7");
                    } else if (mask == 0) {
                        Console.println("Список дней пуст. Укажите дни 1-7");
                    } else {
                        setAlarmDaysMask(2, mask);
                    }
                }
            }
            else if (action.startsWith("list")) {
                String daysStr = action.substring(4);
                daysStr.trim();
                if (alarmNum != 2) {
                    Console.println("Дни недели доступны только для будильника 2");
                } else if (daysStr.length() == 0) {
                    Console.println("Нужно указать: workdays, weekends или all");
                } else if (!isDaysKeyword(daysStr) && !containsDayDigits(daysStr)) {
                    Console.println("Неверный формат. Используйте workdays/weekends/all или список 1-7");
                } else {
                    uint8_t mask = parseDaysMask(daysStr);
                    if (mask == 0) {
                        Console.println("Список дней пуст. Укажите дни 1-7 или presets");
                    } else {
                        setAlarmDaysMask(2, mask);
                    }
                }
            }
            else if (action.equals("enable") || action.equals("on")) {
                if (!enableAlarm(alarmNum)) Console.println("Не удалось включить будильник");
            }
            else if (action.equals("disable") || action.equals("off")) {
                if (!disableAlarm(alarmNum)) Console.println("Не удалось отключить будильник");
            }
            else if (action.equals("status") || action.equals("")) {
                printAlarmStatus();
            }
            else {
                Console.println("Неизвестная команда будильника. Введите 'help' для справки");
            }
        }
    }
    else {
        Console.println("Неизвестная команда. Введите 'help' для справки");
    }
}

// Реализации меню "Звук и дисплей" и "Wi‑Fi/NTP" вынесены в menu_display_wifi.cpp

// Реализации меню "Информация" и "Конфигурация" вынесены в menu_info_config.cpp

// ======================= БАЗОВЫЕ КОМАНДЫ (работают всегда) =======================

void printQuickHelp() {
    Console.println("\n=== ОСНОВНЫЕ КОМАНДЫ ===");

    Console.println("  time / t     - Текущее время");
    Console.println("  menu / m     - Главное меню");
    Console.println("  sync         - Синхронизировать с NTP");
    Console.println("  antipoison / a - Антиотравление");
    Console.println("  reset / rst  - Перезагрузить устройство");
    Console.println("  ver          - Версия ПО, контракта и идентичность (машиночитаемо)");
    Console.println("  log          - Журнал: последние ~16 КБ вывода");
    Console.println("  log err      - Ошибки и аварийные перезагрузки (хранятся во флеше)");
    Console.println("  log clear    - Очистить журнал ошибок");
    Console.println("  diag         - Диагностика: счётчики сбоев, память, стеки задач, остановки цикла");
    Console.println("  net          - Состояние сети и адрес веб-интерфейса");
    Console.println("  sd           - Карта microSD: смонтирована ли, объём, файлы в /alarms и /system");

    Console.println("\n  Работа с беспроводными интерфейсами:\n");
    Console.println("  ota on/off   - OTA: постоянно открыта, пока есть сеть / выключить");
    Console.println("  ota status   - Статус OTA");
    Console.println("  help / ?     - Это сообщение");
    Console.println("==========================\n");
}

// Вспомогательные функции (реализация)

void printSettings() {
    Console.println("\n=== ТЕКУЩАЯ КОНФИГУРАЦИЯ ===");
    Console.println("(Небольшая часть параметров приведена ниже)");
    // Пример вывода основных настроек
    Console.print("Локация: ");
    Console.println(config.time_config.timezone_name[0] ? config.time_config.timezone_name : "(не установлена)");
    Console.print("Режим: ");
    Console.println(config.time_config.automatic_localtime ? "ezTime (online)" : "Таблица (offline)");
    Console.print("Текущее смещение: UTC");
    Console.println(config.time_config.current_offset >= 0 ? "+" : "");
    Console.println(config.time_config.current_offset);
    Console.print("DST активен: ");
    Console.println(config.time_config.current_dst_active ? "YES" : "NO");
}

// Функции setManualTimezone() и setManualTimezoneOffset() удалены как мёртвый код:
// они нигде не вызывались и опирались на дублирующую таблицу tz_presets[].
// Выбор зоны выполняется в handleTimeMenu() через канонический путь
// (listAvailableTimezones / getPresetByIndex / setTimezone / setupManualOffset).

void enableAutoTimezone() {
    // Запрещаем переключение в автоматический режим для Manual preset
    if (strcmp(config.time_config.timezone_name, "MANUAL") == 0) {
        Console.println("\n✖ Ошибка: Невозможно включить автоматический режим для ручной настройки.");
        Console.println("Используйте команду 'tz list' для выбора часового пояса из списка.");
        return;
    }
    
    config.time_config.automatic_localtime = true;
    initTimezone(); // попытаться загрузить ezTime
    saveConfig();
    Console.println("\nРежим ezTime (online) включен");
}

void disableAutoTimezone() {
    config.time_config.automatic_localtime = false;
    initTimezone(); // переключиться на локальную таблицу
    saveConfig();
    Console.println("\nРежим локальной таблицы (offline) включен");
}

void enableAutoSync() {
    config.time_config.auto_sync_enabled = true;
    saveConfig();
    Console.println("\nАвтоматическая синхронизация времени ВКЛЮЧЕНА");
}

void disableAutoSync() {
    config.time_config.auto_sync_enabled = false;
    saveConfig();
    Console.println("\nАвтоматическая синхронизация времени ОТКЛЮЧЕНА");
    Console.println("Время можно установить вручную или синхронизировать командой 'sync'");
}

void printMappingMenuCommands() {
    Console.println("\nНавигация:");
    Console.println("  back / b      - Назад в предыдущее меню");
    Console.println("  menu / m      - Главное меню");
    Console.println("  out / o       - Выход из режима настройки");
    Console.println("==========================\n");
}
