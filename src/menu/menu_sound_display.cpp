#include "light_sensor.h"
#include "console_io.h"
#include "led_strip.h"
#include "menu/menu_manager.h"

#include "config.h"
#include "hardware.h"
#include "platform_profile.h"
#include "time_utils.h"

#include <Arduino.h>

namespace {

static bool isAlarmFeatureEnabled() {
    return platformGetCapabilities().alarm_enabled;
}

static bool isNixClockForUserMenu() {
    return (config.clock_type == CLOCK_TYPE_NIXIE || config.clock_type == CLOCK_TYPE_NIXIE_HAND);
}

// Полуинтервал [start, end):
// 0-24 = весь день; 0-23 = до 22:59 включительно; 23-6 = через полночь.
static bool parseHourRange(const String &raw, uint8_t &startHour, uint8_t &endHour) {
    String s = raw;
    s.trim();
    int dash = s.indexOf('-');
    if (dash <= 0 || dash >= static_cast<int>(s.length()) - 1) {
        return false;
    }

    String a = s.substring(0, dash);
    String b = s.substring(dash + 1);
    a.trim();
    b.trim();
    if (a.length() == 0 || b.length() == 0) return false;

    for (size_t i = 0; i < a.length(); ++i) if (!isDigit(a[i])) return false;
    for (size_t i = 0; i < b.length(); ++i) if (!isDigit(b[i])) return false;

    int sa = a.toInt();
    int sb = b.toInt();
    if (sa < 0 || sa > 24 || sb < 0 || sb > 24) return false;

    startHour = static_cast<uint8_t>(sa);
    endHour = static_cast<uint8_t>(sb);
    return true;
}

static bool parseDisplayActivityTimesCommand(const String& raw,
                                             uint8_t& start1,
                                             uint8_t& end1,
                                             uint8_t& start2,
                                             uint8_t& end2) {
    String s = raw;
    s.trim();

    const int sep = s.indexOf(' ');
    if (sep <= 0 || sep >= static_cast<int>(s.length()) - 1) {
        return false;
    }

    String r1 = s.substring(0, sep);
    String r2 = s.substring(sep + 1);
    r1.trim();
    r2.trim();

    if (!parseHourRange(r1, start1, end1) || !parseHourRange(r2, start2, end2)) {
        return false;
    }

    // Первый интервал: утро/день (0..12), второй: день/вечер (12..24)
    if (start1 > 12 || end1 > 12) {
        return false;
    }
    if (start2 < 12 || end2 < 12) {
        return false;
    }

    // Для этой команды запрещаем перенос через границы внутри полуинтервалов.
    if (start1 > end1 || start2 > end2) {
        return false;
    }

    return true;
}

static void formatDisplayActivityIntervals(uint8_t start1,
                                           uint8_t end1,
                                           uint8_t start2,
                                           uint8_t end2,
                                           char* out,
                                           size_t outSize) {
    if (!out || outSize == 0) {
        return;
    }

    struct Interval {
        uint8_t start;
        uint8_t end;
    };

    Interval intervals[2] = {
        {start1, end1},
        {start2, end2}
    };

    Interval normalized[2];
    uint8_t count = 0;
    for (uint8_t i = 0; i < 2; ++i) {
        const uint8_t s = intervals[i].start;
        const uint8_t e = intervals[i].end;
        if (s > 24 || e > 24 || s == e) {
            continue;
        }
        normalized[count++] = {s, e};
    }

    if (count == 0) {
        strlcpy(out, "нет активных интервалов", outSize);
        return;
    }

    if (count == 2 && normalized[1].start < normalized[0].start) {
        const Interval tmp = normalized[0];
        normalized[0] = normalized[1];
        normalized[1] = tmp;
    }

    Interval merged[2];
    uint8_t mergedCount = 0;
    for (uint8_t i = 0; i < count; ++i) {
        if (mergedCount == 0) {
            merged[mergedCount++] = normalized[i];
            continue;
        }

        Interval& last = merged[mergedCount - 1];
        if (normalized[i].start <= last.end) {
            if (normalized[i].end > last.end) {
                last.end = normalized[i].end;
            }
        } else {
            merged[mergedCount++] = normalized[i];
        }
    }

    if (mergedCount == 1) {
        snprintf(out, outSize, "%u-%u",
                 static_cast<unsigned>(merged[0].start),
                 static_cast<unsigned>(merged[0].end));
        return;
    }

    snprintf(out, outSize, "%u-%u, %u-%u",
             static_cast<unsigned>(merged[0].start),
             static_cast<unsigned>(merged[0].end),
             static_cast<unsigned>(merged[1].start),
             static_cast<unsigned>(merged[1].end));
}

} // namespace

// ======================= МЕНЮ ЗВУКА И ДИСПЛЕЯ (уровень 2) =======================

// Мелодии боя: номера файлов в /bells, 0 — стандартная
static void printBellMelodies() {
    auto line = [](const char* label, const char* prefix, uint8_t n, const char* zero) {
        if (n) Console.printf("\n║ %s%s%u", label, prefix, static_cast<unsigned>(n));
        else Console.printf("\n║ %s%s", label, zero);
    };
    line("Мелодия удара:        ", "hour_", config.chime_hour, "стандартная");
    line("Мелодия четверти:     ", "quarter_", config.chime_quarter, "стандартная");
    line("Мелодия 12-час. боя:  ", "noon_", config.noon_melody, "нет (12 ударов)");
}

void printDisplayMenu() {
    const bool nixClock = isNixClockForUserMenu();
    const bool soundEnabled = isAlarmFeatureEnabled();
    char displayIntervalsWorkdays[40] = {0};
    char displayIntervalsHolidays[40] = {0};
    formatDisplayActivityIntervals(config.display_active_start_hour,
                                   config.display_active_end_hour,
                                   config.display_active_start_hour_2,
                                   config.display_active_end_hour_2,
                                   displayIntervalsWorkdays,
                                   sizeof(displayIntervalsWorkdays));
    formatDisplayActivityIntervals(config.display_holiday_active_start_hour,
                                   config.display_holiday_active_end_hour,
                                   config.display_holiday_active_start_hour_2,
                                   config.display_holiday_active_end_hour_2,
                                   displayIntervalsHolidays,
                                   sizeof(displayIntervalsHolidays));

    Console.println("\n=== ЗВУК И ДИСПЛЕЙ ===");
    Console.print("\n╔════════════════════════════════════════════════════");
    Console.print("\n║                  ТЕКУЩИЕ НАСТРОЙКИ");
    Console.print("\n╠════════════════════════════════════════════════════");
    if (soundEnabled) {
        Console.printf("\n║ Громкость будильника: %3u%%", static_cast<unsigned>(config.alarm_volume));
        Console.printf("\n║ Громкость боя:        %3u%%", static_cast<unsigned>(config.chime_volume));
        Console.printf("\n║ Громк. уведомлений:   %3u%%", static_cast<unsigned>(config.notification_volume));
        Console.printf("\n║ Бой:                  %s", chimeModeName(config.chimes_per_hour));
        printBellMelodies();
        {
            char bell[32];
            formatBellIntervals(bell, sizeof(bell));
            Console.printf("\n║ Активность боя:       %s", bell);
        }
        Console.printf("\n║ Приветствие:          %s", config.startup_sound_enabled ? "on" : "off");
    } else {
        Console.print("\n║ Звуковая подсистема отключена в инженерном меню");
    }
    Console.print("\n╠══════════════════════════════");
    if (nixClock) {
        Console.printf("\n║ Активность (будни):   %s", displayIntervalsWorkdays);
        Console.printf("\n║ Активность (выходн.): %s", displayIntervalsHolidays);
        Console.printf("\n║ Автояркость:          %s", config.brightness_control_enabled ? "ВКЛ" : "ВЫКЛ");
        Console.printf("\n║ Порог max яркости:    %u", static_cast<unsigned>(config.brightness_sensor_max));
        Console.printf("\n║ Порог min яркости:    %u", static_cast<unsigned>(config.brightness_sensor_min));
        if (config.led_module) {
            Console.printf("\n║ Подсветка:            %s, яркость %u%%", config.led_on ? "ВКЛ" : "ВЫКЛ",
                          static_cast<unsigned>(config.led_brightness));
            if (config.led_gradient) Console.print("\n║ Цвет подсветки:       авто");
            else Console.printf("\n║ Цвет подсветки:       #%02X%02X%02X", config.led_color[0], config.led_color[1], config.led_color[2]);
        } else {
            Console.print("\n║ Подсветка:            модуль не установлен");
        }
    } else {
        Console.print("\n║ Параметры дисплея недоступны для данного типа часов");
    }
    Console.print("\n╚════════════════════════════════════════════════════\n");
    if (soundEnabled) {
        Console.println("\nНастройка громкости:");
        Console.println("  set alarm volume / sav 0...100      - Уровень громкости будильника");
        Console.println("  set bell volume / sbv 0...100       - Уровень громкости боя");
        Console.println("  set notify volume / snv 0...100     - Уровень прочих уведомлений (BLE/SFX)");

        Console.println("\nНастройка боя:");
        Console.println("  bells per hour / bph 0|1|2|4|12     - бой: 1=часовой, 2=получасовой, 4=четвертной, 12=12-часовой, 0=выкл");
        Console.println("  bhour N / bquarter N / bnoon N   - мелодия удара / четверти / 12-часового боя: N — файл");
        Console.println("                                        /bells/hour_N, quarter_N, noon_N; 0 — стандартная (для bnoon — 12 ударов)");
        Console.println("  bells time activity / bta HH-HH [HH2-HH2] - Активность боя: один или два интервала [start,end)");
        Console.println("\nПриветственная мелодия:");
        Console.println("  start_sound on/off                     - Вкл/выкл приветственную мелодию при старте");
    } else {
        Console.println("\nЗвуковая подсистема отключена в инженерном меню. Команды настройки звука недоступны.");
    }
    if (nixClock) {
        Console.println("\nНастройки дисплея:");
        Console.println("  display activity workdays / daw HH-HH HH2-HH2  - Активность дисплея (будни)");
        Console.println("  display activity holidays / dah HH-HH HH2-HH2  - Активность дисплея (выходные)");
        Console.println("  display activity copy w2h / dacw               - Копировать будни -> выходные");
        Console.println("  display activity copy h2w / dach               - Копировать выходные -> будни");
        Console.println("   До и после полудня (0-12 и 12-24) - полуинтервал [start,end), например: 0-8 16-24");

        Console.println("\n  brightness control on/off / bc1/bc0 - Вкл/выкл управление яркостью");
        Console.println("  max brightness learning / mbe         - Обучение порога max яркости");
        Console.println("  smallest brightness learning / sbe    - Обучение порога min яркости");

        if (config.led_module) {
            Console.println("\nПодсветка:");
            Console.println("  rgb on/off                            - Вкл/выкл подсветку");
            Console.println("  rgb br 0...100                        - Яркость при лампах на 100%, дальше следует за лампами");
            Console.println("  rgb auto on/off                       - Цвет подсветки: авто (плавно меняется) или свой");
            Console.println("  rgb color RRGGBB                      - Свой цвет, когда авто выключено");
            Console.println("  rgb                                   - Состояние подсветки");
        }
    }
        else {
        Console.println("\nПараметры дисплея недоступны для данного типа часов.");
    }

    printMappingMenuCommands();
}

void handleDisplayMenu(String command) {
    if (handleCommonMenuCommands(command, printDisplayMenu)) return;

    String cmd = command;
    cmd.trim();
    String lower = cmd;
    lower.toLowerCase();

    if (lower.startsWith("set alarm volume ") || lower.startsWith("sav ")) {
        String arg = lower.startsWith("sav ") ? lower.substring(4) : lower.substring(17);
        arg.trim();
        int v = arg.toInt();
        if (arg.length() == 0 || v < 0 || v > 100) {
            Console.println("Неверное значение. Используйте 0...100");
        } else {
            config.alarm_volume = static_cast<uint8_t>(v);
            saveConfig();
            Console.printf("Громкость будильника: %u%%\n", static_cast<unsigned>(config.alarm_volume));
        }
        printDisplayMenu();
        return;
    }

    if (lower.startsWith("set bell volume ") ||
        lower.startsWith("sbv ")) {
        String arg;
        if (lower.startsWith("sbv ")) {
            arg = lower.substring(4);
        } else {
            arg = lower.substring(16);
        }
        arg.trim();
        int v = arg.toInt();
        if (arg.length() == 0 || v < 0 || v > 100) {
            Console.println("Неверное значение. Используйте 0...100");
        } else {
            config.chime_volume = static_cast<uint8_t>(v);
            saveConfig();
            Console.printf("Громкость боя: %u%%\n", static_cast<unsigned>(config.chime_volume));
        }
        printDisplayMenu();
        return;
    }

    if (lower.startsWith("set notify volume ") || lower.startsWith("snv ")) {
        String arg;
        if (lower.startsWith("snv ")) {
            arg = lower.substring(4);
        } else {
            arg = lower.substring(18);
        }
        arg.trim();
        int v = arg.toInt();
        if (arg.length() == 0 || v < 0 || v > 100) {
            Console.println("Неверное значение. Используйте 0...100");
        } else {
            config.notification_volume = static_cast<uint8_t>(v);
            saveConfig();
            Console.printf("Громкость уведомлений: %u%%\n", static_cast<unsigned>(config.notification_volume));
        }
        printDisplayMenu();
        return;
    }

    if (lower.startsWith("bells per hour ") ||
        lower.startsWith("bph ")) {
        String arg;
        if (lower.startsWith("bph ")) {
            arg = lower.substring(4);
        } else {
            arg = lower.substring(15);
        }
        arg.trim();
        // число (0|1|2|4) или название: off / hour / half / quarter
        int v = -1;
        if (arg == "off") v = 0;
        else if (arg == "hour") v = 1;
        else if (arg == "half") v = 2;
        else if (arg == "quarter") v = 4;
        else if (arg == "noon") v = 12;
        else if (arg.length() >= 1 && arg.length() <= 2 && isDigit(arg[0]) && isDigit(arg[arg.length() - 1])) v = arg.toInt();
        if (!(v == 0 || v == 1 || v == 2 || v == 4 || v == 12)) {
            Console.println("Неверное значение. Бой: 1 (hour) — часовой, 2 (half) — получасовой, 4 (quarter) — четвертной, 12 (noon) — 12-часовой, 0 (off) — выкл");
        } else {
            config.chimes_per_hour = static_cast<uint8_t>(v);
            saveConfig();
            Console.printf("Бой установлен: %s\n", chimeModeName(config.chimes_per_hour));
        }
        printDisplayMenu();
        return;
    }

    // Мелодии боя: номера файлов в /bells (удар, четверть, 12-часовой бой)
    if (lower.startsWith("bhour ") || lower.startsWith("bquarter ") || lower.startsWith("bnoon ")) {
        const int sp = lower.indexOf(' ');
        const String fn = lower.substring(0, sp);
        String arg = lower.substring(sp + 1);
        arg.trim();
        bool digits = arg.length() >= 1 && arg.length() <= 2;
        for (size_t i = 0; i < arg.length(); ++i) digits = digits && isDigit(arg[i]);
        if (!digits) {
            Console.printf("Неверное значение. %s 0..99\n", fn.c_str());
        } else {
            const uint8_t n = static_cast<uint8_t>(arg.toInt());
            if (fn == "bhour") config.chime_hour = n;
            else if (fn == "bquarter") config.chime_quarter = n;
            else config.noon_melody = n;
            saveConfig();
            printBellMelodies();
            Console.println();
        }
        printDisplayMenu();
        return;
    }

    if (lower.startsWith("bells time activity ") ||
        lower.startsWith("bta ")) {
        String arg;
        if (lower.startsWith("bta ")) {
            arg = lower.substring(4);
        } else {
            arg = lower.substring(20);
        }
        arg.trim();
        // bta 8-23 — один интервал (второй выключается); bta 8-12 14-22 — два (например, днём тихо)
        uint8_t sh = 0, eh = 24, sh2 = 0, eh2 = 0;
        const int sp = arg.indexOf(' ');
        const bool ok = sp < 0 ? parseHourRange(arg, sh, eh)
                               : (parseHourRange(arg.substring(0, sp), sh, eh) && parseHourRange(arg.substring(sp + 1), sh2, eh2));
        if (!ok) {
            Console.println("Неверный формат. Используйте HH-HH или HH-HH HH2-HH2, например: 8-23 или 8-12 14-22");
        } else {
            config.chime_active_start_hour = sh;
            config.chime_active_end_hour = eh;
            config.chime_active_start_hour_2 = sh2;
            config.chime_active_end_hour_2 = eh2;
            saveConfig();
            char bell[32];
            formatBellIntervals(bell, sizeof(bell));
            Console.printf("Активность боя: %s\n", bell);
        }
        printDisplayMenu();
        return;
    }

    if (isNixClockForUserMenu()) {
        if (lower.equals("bc1") || lower.equals("brightness control on")) {
            config.brightness_control_enabled = true;
            saveConfig();
            Console.println("Управление яркостью: ВКЛЮЧЕНО");
            printDisplayMenu();
            return;
        }

        if (lower.startsWith("start_sound ") || lower.equals("start_sound on") || lower.equals("start_sound off")) {
            String arg;
            if (lower.startsWith("start_sound ")) {
                arg = lower.substring(12);
            } else if (lower.equals("start_sound on")) {
                arg = "on";
            } else if (lower.equals("start_sound off")) {
                arg = "off";
            }
            arg.trim();
            if (arg.equals("on")) {
                config.startup_sound_enabled = true;
                if (config.startup_melody == 0) config.startup_melody = 255;
                saveConfig();
                Console.println("Приветствие: on");
            } else if (arg.equals("off")) {
                config.startup_sound_enabled = false;
                config.startup_melody = 0;
                saveConfig();
                Console.println("Приветствие: off");
            } else {
                Console.println("Неверный аргумент. Используйте: start_sound on  или start_sound off");
            }
            printDisplayMenu();
            return;
        }

        if (lower.equals("bc0") || lower.equals("brightness control off")) {
            config.brightness_control_enabled = false;
            saveConfig();
            Console.println("Управление яркостью: ОТКЛЮЧЕНО");
            printDisplayMenu();
            return;
        }

        // Пороги — освещённость в люксах с датчика VEML7700 в момент нажатия
        if (lower.equals("mbe") || lower.equals("max brightness learning")) {
            float lux = 0;
            if (!lightSensorLux(lux)) {
                Console.println("ERR датчик света не отвечает — порог не изменён");
                return;
            }
            config.brightness_sensor_max = static_cast<uint16_t>(constrain(lux + 0.5f, 1.0f, 65535.0f));
            if (config.brightness_sensor_min >= config.brightness_sensor_max) {
                config.brightness_sensor_min = config.brightness_sensor_max / 10;   // «темно» ниже «светло»
            }
            saveConfig();
            Console.printf("Порог «светло» сохранён: %u лк\n", static_cast<unsigned>(config.brightness_sensor_max));
            printDisplayMenu();
            return;
        }

        if (lower.equals("sbe") || lower.equals("smallest brightness learning")) {
            float lux = 0;
            if (!lightSensorLux(lux)) {
                Console.println("ERR датчик света не отвечает — порог не изменён");
                return;
            }
            const uint16_t v = static_cast<uint16_t>(constrain(lux + 0.5f, 0.0f, 65535.0f));
            if (v >= config.brightness_sensor_max) {
                Console.printf("ERR сейчас %u лк — не темнее порога «светло» (%u лк). Затемните и повторите\n",
                              static_cast<unsigned>(v), static_cast<unsigned>(config.brightness_sensor_max));
            } else {
                config.brightness_sensor_min = v;
                saveConfig();
                Console.printf("Порог «темно» сохранён: %u лк\n", static_cast<unsigned>(config.brightness_sensor_min));
            }
            printDisplayMenu();
            return;
        }

        if (lower.equals("display activity copy w2h") || lower.equals("dacw")) {
            config.display_holiday_active_start_hour = config.display_active_start_hour;
            config.display_holiday_active_end_hour = config.display_active_end_hour;
            config.display_holiday_active_start_hour_2 = config.display_active_start_hour_2;
            config.display_holiday_active_end_hour_2 = config.display_active_end_hour_2;
            saveConfig();

            char mergedIntervals[40] = {0};
            formatDisplayActivityIntervals(config.display_holiday_active_start_hour,
                                          config.display_holiday_active_end_hour,
                                          config.display_holiday_active_start_hour_2,
                                          config.display_holiday_active_end_hour_2,
                                          mergedIntervals,
                                          sizeof(mergedIntervals));
            Console.printf("Активность дисплея (выходные) скопирована из будней: %s\n", mergedIntervals);
            printDisplayMenu();
            return;
        }

        if (lower.equals("display activity copy h2w") || lower.equals("dach")) {
            config.display_active_start_hour = config.display_holiday_active_start_hour;
            config.display_active_end_hour = config.display_holiday_active_end_hour;
            config.display_active_start_hour_2 = config.display_holiday_active_start_hour_2;
            config.display_active_end_hour_2 = config.display_holiday_active_end_hour_2;
            saveConfig();

            char mergedIntervals[40] = {0};
            formatDisplayActivityIntervals(config.display_active_start_hour,
                                          config.display_active_end_hour,
                                          config.display_active_start_hour_2,
                                          config.display_active_end_hour_2,
                                          mergedIntervals,
                                          sizeof(mergedIntervals));
            Console.printf("Активность дисплея (будни) скопирована из выходных: %s\n", mergedIntervals);
            printDisplayMenu();
            return;
        }

        if (lower.startsWith("display activity workdays ") || lower.startsWith("daw ") ||
            lower.startsWith("display activity times ") || lower.startsWith("dat ")) {
            String arg;
            if (lower.startsWith("daw ")) {
                arg = lower.substring(4);
            } else if (lower.startsWith("display activity workdays ")) {
                arg = lower.substring(26);
            } else if (lower.startsWith("dat ")) {
                arg = lower.substring(4);
            } else {
                arg = lower.substring(23);
            }
            arg.trim();
            uint8_t s1 = 0, e1 = 0, s2 = 12, e2 = 12;
            if (!parseDisplayActivityTimesCommand(arg, s1, e1, s2, e2)) {
                Console.println("Неверный формат. Используйте: daw HH-HH HH2-HH2");
                Console.println("Ограничение: первый интервал 0..12, второй 12..24 (например: daw 2-12 12-16)");
            } else {
                config.display_active_start_hour = s1;
                config.display_active_end_hour = e1;
                config.display_active_start_hour_2 = s2;
                config.display_active_end_hour_2 = e2;
                saveConfig();
                char mergedIntervals[40] = {0};
                formatDisplayActivityIntervals(config.display_active_start_hour,
                                              config.display_active_end_hour,
                                              config.display_active_start_hour_2,
                                              config.display_active_end_hour_2,
                                              mergedIntervals,
                                              sizeof(mergedIntervals));
                Console.printf("Активность дисплея (будни): %s\n", mergedIntervals);
            }
            printDisplayMenu();
            return;
        }

        if (lower.startsWith("display activity holidays ") || lower.startsWith("dah ")) {
            String arg = lower.startsWith("dah ") ? lower.substring(4) : lower.substring(26);
            arg.trim();
            uint8_t s1 = 0, e1 = 0, s2 = 12, e2 = 12;
            if (!parseDisplayActivityTimesCommand(arg, s1, e1, s2, e2)) {
                Console.println("Неверный формат. Используйте: dah HH-HH HH2-HH2");
                Console.println("Ограничение: первый интервал 0..12, второй 12..24 (например: dah 2-12 12-16)");
            } else {
                config.display_holiday_active_start_hour = s1;
                config.display_holiday_active_end_hour = e1;
                config.display_holiday_active_start_hour_2 = s2;
                config.display_holiday_active_end_hour_2 = e2;
                saveConfig();
                char mergedIntervals[40] = {0};
                formatDisplayActivityIntervals(config.display_holiday_active_start_hour,
                                              config.display_holiday_active_end_hour,
                                              config.display_holiday_active_start_hour_2,
                                              config.display_holiday_active_end_hour_2,
                                              mergedIntervals,
                                              sizeof(mergedIntervals));
                Console.printf("Активность дисплея (выходные): %s\n", mergedIntervals);
            }
            printDisplayMenu();
            return;
        }
    }

    Console.println("Неизвестная команда. Введите 'help' для справки");
    printDisplayMenu();
}
