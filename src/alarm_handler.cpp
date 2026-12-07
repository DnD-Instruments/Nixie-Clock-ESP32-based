#include "console_io.h"
#include "alarm_handler.h"
#include "config.h"
#include "time_utils.h"
#include "timezone_manager.h"
#include "platform_profile.h"
#include "audio_task.h"

#include "chime_scheduler.h"

// Состояние звонка
static bool g_ringing = false;
static uint32_t g_ringStartMs = 0;
static uint32_t g_ringLastPlayMs = 0;
static uint8_t g_ringMelody = 1;
static uint8_t g_ringAlarm = 1;
static constexpr uint32_t kRingMinMs = 60000;   // минимальное время звонка

static bool g_tail = false;                     // минута прошла, последний трек доигрывает
static uint32_t g_glanceFromMs = 0;             // будильник выключен рукой: лампы ещё горят
static bool g_glance = false;
static constexpr uint32_t kGlanceMs = 15000;

bool alarmIsRinging() { return g_ringing; }
bool alarmIsActive() { return g_ringing || g_tail; }
bool alarmWantsLamps() { return alarmIsActive() || g_glance; }

void alarmStopRinging() {
    if (!alarmIsActive()) return;
    g_ringing = g_tail = false;
    audioAlarmRamp(false);
    g_glance = true;
    g_glanceFromMs = millis();
    audioStopPlayback();
    Console.printf("\n[ALARM %u] Выключен\n", static_cast<unsigned>(g_ringAlarm));
}

void alarmService() {
    const uint32_t now = millis();
    if (g_glance && now - g_glanceFromMs >= kGlanceMs) g_glance = false;
    if (g_tail && !audioIsPlaying() && now - g_ringLastPlayMs > 1500) { g_tail = false; audioAlarmRamp(false); }
    if (!g_ringing) return;
    if (now - g_ringStartMs >= kRingMinMs) {
        g_ringing = false;
        g_tail = true;       // минута прошла: текущий трек доигрывает, повторов больше нет
        Console.printf("\n[ALARM %u] Минута звонка прошла\n", static_cast<unsigned>(g_ringAlarm));
        return;
    }
    // короткая мелодия кончилась — запускаем снова (пауза: команда в очереди аудио не сразу «играет»)
    if (!audioIsPlaying() && now - g_ringLastPlayMs > 1500) {
        g_ringLastPlayMs = now;
        (void)audioPlayAlarmMelody(g_ringMelody, g_ringAlarm);
    }
}

static bool alarmFeatureEnabled() {
    return platformGetCapabilities().alarm_enabled;
}

// Установка будильника (общая функция)
bool setAlarm(uint8_t alarmNum, const String &timeStr) {
    if (!alarmFeatureEnabled()) {
        Console.print("\n[ALARM] Модуль будильника отключён в инженерном меню");
        return false;
    }

    int hours, minutes;
    if (sscanf(timeStr.c_str(), "%d:%d", &hours, &minutes) != 2) {
        Console.print("\nОшибка формата. Используйте HH:MM");
        return false;
    }

    if (hours < 0 || hours > 23 || minutes < 0 || minutes > 59) {
        Console.print("\nОшибка: некорректное время (00:00 - 23:59)");
        return false;
    }

    if (alarmNum == 1) {
        config.alarm1.hour = hours;
        config.alarm1.minute = minutes;
        config.alarm1.enabled = true;
    } else if (alarmNum == 2) {
        config.alarm2.hour = hours;
        config.alarm2.minute = minutes;
        config.alarm2.enabled = true;
    } else {
        Console.print("\nОшибка: неверный номер будильника (1 или 2)");
        return false;
    }

    saveConfig();
    Console.printf("Будильник %d установлен на %02d:%02d\n", alarmNum, hours, minutes);
    return true;
}

// Установка номера мелодии для будильника
bool setAlarmMelody(uint8_t alarmNum, uint8_t melody) {
    if (!alarmFeatureEnabled()) {
        Console.print("\n[ALARM] Модуль будильника отключён в инженерном меню");
        return false;
    }

    if (melody == 0) {
        Console.print("\nОшибка: номер мелодии должен быть >= 1");
        return false;
    }

    if (alarmNum == 1) {
        config.alarm1.melody = melody;
    } else if (alarmNum == 2) {
        config.alarm2.melody = melody;
    } else {
        Console.print("\nОшибка: неверный номер будильника (1 или 2)");
        return false;
    }

    saveConfig();
    Console.printf("Будильник %d: мелодия установлена на %d\n", alarmNum, melody);
    return true;
}

// Установка режима одноразового будильника (только для будильника 1)
bool setAlarmOnceMode(uint8_t alarmNum, bool once) {
    if (!alarmFeatureEnabled()) {
        Console.print("\n[ALARM] Модуль будильника отключён в инженерном меню");
        return false;
    }

    if (alarmNum != 1) {
        Console.print("\nОшибка: режим once доступен только для будильника 1");
        return false;
    }

    config.alarm1.once = once;
    saveConfig();
    Console.printf("Будильник 1: режим %s\n", once ? "одноразовый" : "ежедневный");
    return true;
}

// Установка маски дней недели (только для будильника 2)
bool setAlarmDaysMask(uint8_t alarmNum, uint8_t daysMask) {
    if (!alarmFeatureEnabled()) {
        Console.print("\n[ALARM] Модуль будильника отключён в инженерном меню");
        return false;
    }

    if (alarmNum != 2) {
        Console.print("\nОшибка: маска дней доступна только для будильника 2");
        return false;
    }

    if ((daysMask & 0x7F) == 0) {
        Console.print("\nОшибка: нужен хотя бы один день");
        return false;
    }
    config.alarm2.days_mask = daysMask & 0x7F;
    saveConfig();
    Console.printf("Будильник 2: маска дней обновлена (0x%02X)\n", daysMask);
    return true;
}

static bool isDayInMask(uint8_t mask, int tm_wday) {
    // tm_wday: 0=Sun, 1=Mon, ... 6=Sat
    uint8_t bit = (tm_wday == 0) ? 6 : static_cast<uint8_t>(tm_wday - 1);
    return (mask & (1 << bit)) != 0;
}

static String formatDaysMask(uint8_t mask) {
    if (mask == 0) return String("нет");
    const char* names[7] = {"Пн", "Вт", "Ср", "Чт", "Пт", "Сб", "Вс"};
    String out;
    for (uint8_t i = 0; i < 7; ++i) {
        if (mask & (1 << i)) {
            if (out.length() > 0) out += " ";
            out += names[i];
        }
    }
    return out;
}

// Проверка срабатывания будильников
void checkAlarms() {
    if (!alarmFeatureEnabled()) {
        return;
    }

    time_t now_utc = getCurrentUTCTime();
    if (now_utc == 0) {
        return;  // Время не получено
    }

    // Конвертируем UTC в локальное время для будильников
    time_t now_local = utcToLocal(now_utc);
    struct tm timeinfo;
    gmtime_r(&now_local, &timeinfo);  // now_local уже со смещением

    checkAlarmsAtTick(now_utc, timeinfo);
}

// Минута, уже проверенная на будильники (локальное время / 60), и минута последнего срабатывания
// каждого будильника — чтобы при скачке времени назад не прозвенеть дважды.
static int64_t g_alarmCheckedMinute = -1;
static int64_t g_alarmFiredMinute[2] = {-1, -1};
static constexpr int64_t kAlarmCatchUpMinutes = 3;   // догоняем не дальше: дальше — уже не будильник

static void checkAlarmsAtMinute(time_t now_utc, const tm& local_timeinfo, int64_t minuteKey);

// Будильник проверяется на первом тике каждой новой минуты, а не только в секунду 00:
// если цикл стоял (поиск сетей, приём файла, запись во флеш) и тик 00 пропал, звонок не теряется.
// Пропущенные целиком минуты (до kAlarmCatchUpMinutes) проверяются задним числом.
void checkAlarmsAtTick(time_t now_utc, const tm& local_timeinfo) {
    if (!alarmFeatureEnabled() || config.vacation) {   // режим отпуска: будильники не звонят
        g_alarmCheckedMinute = -1;
        return;
    }
    const time_t localEpoch = utcToLocal(now_utc);
    const int64_t minuteKey = static_cast<int64_t>(localEpoch) / 60;
    if (minuteKey == g_alarmCheckedMinute) return;
    if (g_alarmCheckedMinute >= 0 && minuteKey > g_alarmCheckedMinute + 1 &&
        minuteKey - g_alarmCheckedMinute <= kAlarmCatchUpMinutes) {
        for (int64_t k = g_alarmCheckedMinute + 1; k < minuteKey; ++k) {
            const time_t t = static_cast<time_t>(k * 60);
            tm missed;
            gmtime_r(&t, &missed);
            Console.printf("\n[ALARM][WARN] Тик минуты %02d:%02d пропущен (цикл был занят) — проверяю задним числом",
                           missed.tm_hour, missed.tm_min);
            checkAlarmsAtMinute(now_utc, missed, k);
        }
    }
    g_alarmCheckedMinute = minuteKey;
    checkAlarmsAtMinute(now_utc, local_timeinfo, minuteKey);
}

static void checkAlarmsAtMinute(time_t now_utc, const tm& local_timeinfo, int64_t minuteKey) {
    // Лямбда для проверки одного будильника
    auto checkAlarm = [&local_timeinfo, now_utc, minuteKey](const AlarmSettings &alarm, uint8_t num) {
        if (g_alarmFiredMinute[num - 1] == minuteKey) return;   // эту минуту уже отзвонил
        if (alarm.enabled && 
            alarm.hour == local_timeinfo.tm_hour && 
            alarm.minute == local_timeinfo.tm_min) {

            if (num == 2 && !isDayInMask(alarm.days_mask, local_timeinfo.tm_wday)) {
                return;
            }
            g_alarmFiredMinute[num - 1] = minuteKey;
            
            Console.printf("[ALARM %d] Сработал в %02d:%02d:%02d (локальное время)\n", 
                        num, 
                        local_timeinfo.tm_hour, 
                        local_timeinfo.tm_min, 
                        local_timeinfo.tm_sec);
            
            // Дополнительная информация для отладки
            struct tm utc_tm;
            gmtime_r(&now_utc, &utc_tm);
            
            Console.printf("[ALARM %d] UTC время: %02d:%02d:%02d\n",
                        num,
                        utc_tm.tm_hour,
                        utc_tm.tm_min,
                        utc_tm.tm_sec);

            if (num == 1 && alarm.once) {
                config.alarm1.enabled = false;
                saveConfig();
                Console.println("[ALARM 1] Одноразовый будильник отключён");
            }

            const uint8_t melody = (num == 1) ? config.alarm1.melody : config.alarm2.melody;
            if (platformGetCapabilities().sound_enabled) {
                if (!audioTaskIsRunning()) {
                    audioTaskStart();
                }
                chimeSchedulerCancel();   // будильник важнее боя
                g_ringing = true;
                g_tail = g_glance = false;
                g_ringStartMs = g_ringLastPlayMs = millis();
                g_ringMelody = melody;
                g_ringAlarm = num;
                audioAlarmRamp(config.alarm_ramp_mask & (num == 1 ? 0x01 : 0x02));
                (void)audioPlayAlarmMelody(melody, num);
            }
        }
    };
    
    checkAlarm(config.alarm1, 1);
    checkAlarm(config.alarm2, 2);
}

// Дополнительная функция для проверки времени до будильника (опционально)
uint16_t getMinutesToNextAlarm() {
    time_t now_utc = getCurrentUTCTime();
    if (now_utc == 0) return 0xFFFF;

    time_t now_local_time = utcToLocal(now_utc);
    struct tm now_local;
    gmtime_r(&now_local_time, &now_local);
    
    // Текущее время в минутах от начала дня
    uint16_t currentMinutes = now_local.tm_hour * 60 + now_local.tm_min;

    uint16_t minMinutes = 0xFFFF;  // Максимальное значение

    auto checkAlarmTimeDaily = [currentMinutes, &minMinutes](const AlarmSettings &alarm) {
        if (!alarm.enabled) return;
        uint16_t alarmMinutes = alarm.hour * 60 + alarm.minute;
        uint16_t diff = (alarmMinutes >= currentMinutes)
                            ? (alarmMinutes - currentMinutes)
                            : ((24 * 60 - currentMinutes) + alarmMinutes);
        if (diff < minMinutes) minMinutes = diff;
    };

    auto checkAlarmTimeWeekly = [currentMinutes, &now_local, &minMinutes](const AlarmSettings &alarm) {
        if (!alarm.enabled || alarm.days_mask == 0) return;
        for (uint8_t offset = 0; offset < 7; ++offset) {
            int wday = (now_local.tm_wday + offset) % 7;
            if (!isDayInMask(alarm.days_mask, wday)) continue;
            int diff = static_cast<int>(offset) * 1440 - static_cast<int>(currentMinutes) +
                       static_cast<int>(alarm.hour * 60 + alarm.minute);
            if (diff < 0) continue;
            if (static_cast<uint16_t>(diff) < minMinutes) {
                minMinutes = static_cast<uint16_t>(diff);
            }
        }
    };

    checkAlarmTimeDaily(config.alarm1);
    checkAlarmTimeWeekly(config.alarm2);
    
    return minMinutes;
}

// Функция для отключения будильника
bool disableAlarm(uint8_t alarmNum) {
    if (!alarmFeatureEnabled()) {
        Console.print("\n[ALARM] Модуль будильника отключён в инженерном меню");
        return false;
    }

    if (alarmNum == 1) {
        config.alarm1.enabled = false;
    } else if (alarmNum == 2) {
        config.alarm2.enabled = false;
    } else {
        Console.print("\nОшибка: неверный номер будильника (1 или 2)");
        return false;
    }
    
    saveConfig();
    Console.printf("Будильник %d отключен\n", alarmNum);
    return true;
}

// Функция для включения будильника
bool enableAlarm(uint8_t alarmNum) {
    if (!alarmFeatureEnabled()) {
        Console.print("\n[ALARM] Модуль будильника отключён в инженерном меню");
        return false;
    }

    if (alarmNum == 1) {
        config.alarm1.enabled = true;
    } else if (alarmNum == 2) {
        config.alarm2.enabled = true;
    } else {
        Console.print("\nОшибка: неверный номер будильника (1 или 2)");
        return false;
    }
    
    saveConfig();
    Console.printf("Будильник %d включен\n", alarmNum);
    return true;
}

// Функция для проверки статуса будильника
void printAlarmStatus() {
    if (!alarmFeatureEnabled()) {
        Console.print("\n╔═══════════════════════════════════════════════════════");
        Console.print("\n║                СТАТУС БУДИЛЬНИКОВ");
        Console.print("\n╠═══════════════════════════════════════════════════════");
        Console.print("\n║ Модуль будильника отключён в инженерном меню");
        Console.print("\n╚═══════════════════════════════════════════════════════\n");
        return;
    }

    String alarm1Line;
    if (config.alarm1.enabled) {
        alarm1Line = String("Будильник 1: ВКЛ ") +
                     String(config.alarm1.hour < 10 ? "0" : "") + String(config.alarm1.hour) + ":" +
                     String(config.alarm1.minute < 10 ? "0" : "") + String(config.alarm1.minute) +
                     " (мелодия " + String(config.alarm1.melody) + ", " +
                     (config.alarm1.once ? "once" : "daily") + ")";
    } else {
        alarm1Line = "Будильник 1: ВЫКЛ";
    }

    String alarm2Line;
    if (config.alarm2.enabled) {
        alarm2Line = String("Будильник 2: ВКЛ ") +
                     String(config.alarm2.hour < 10 ? "0" : "") + String(config.alarm2.hour) + ":" +
                     String(config.alarm2.minute < 10 ? "0" : "") + String(config.alarm2.minute) +
                     " (мелодия " + String(config.alarm2.melody) + ", дни: " +
                     formatDaysMask(config.alarm2.days_mask) + ")";
    } else {
        alarm2Line = "Будильник 2: ВЫКЛ";
    }
    
    // Время до ближайшего будильника
    bool anyEnabled = config.alarm1.enabled || config.alarm2.enabled;
    uint16_t minutesToAlarm = getMinutesToNextAlarm();
    String nextAlarmLine;
    if (anyEnabled && minutesToAlarm != 0xFFFF) {
        nextAlarmLine = String("До ближайшего будильника: ") + String(minutesToAlarm) + " минут";
    } else if (!anyEnabled) {
        nextAlarmLine = "Нет активных будильников";
    } else {
        nextAlarmLine = "До ближайшего будильника: нет данных";
    }

    Console.print("\n╔═══════════════════════════════════════════════════════");
    Console.print("\n║                СТАТУС БУДИЛЬНИКОВ");
    Console.print("\n╠═══════════════════════════════════════════════════════");
    Console.printf("\n║ %s", alarm1Line.c_str());
    Console.printf("\n║ %s", alarm2Line.c_str());
    Console.printf("\n║ %s", nextAlarmLine.c_str());
    Console.print("\n╚═══════════════════════════════════════════════════════\n");
}