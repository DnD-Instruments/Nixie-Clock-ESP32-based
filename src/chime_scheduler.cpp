#include "console_io.h"
#include "chime_scheduler.h"

#include <Arduino.h>

#include "audio_task.h"
#include "config.h"
#include "platform_profile.h"
#include "alarm_handler.h"

namespace {

enum class PendingChimeType : uint8_t {
    None = 0,
    Hourly,
    Quarter,
    Noon       // мелодия 12-часового боя (без файла — 12 ударов)
};

struct PendingChimeState {
    PendingChimeType type = PendingChimeType::None;
    uint8_t repeatsRemaining = 0;
    uint8_t thenHourly = 0;   // после серии четвертей — столько ударов часового боя
};

static PendingChimeState pendingChime;
static int32_t lastChimeQuarterMarker = -1;

static bool isHourInHalfOpenRange(uint8_t hour, uint8_t startHour, uint8_t endHour) {
    if (hour > 23 || startHour > 24 || endHour > 24) {
        return true;
    }

    if (startHour == 0 && endHour == 24) {
        return true;
    }

    if (startHour == endHour) {
        return false;
    }

    if (startHour < endHour) {
        return (hour >= startHour) && (hour < endHour);
    }

    return (hour >= startHour) || (hour < endHour);
}

static bool isBellActiveBySchedule(const tm& localTm) {
    const uint8_t hour = static_cast<uint8_t>((localTm.tm_hour < 0) ? 0 : (localTm.tm_hour % 24));
    // Два интервала (например, утро и вечер — днём тихо); второй выключен, если начало = концу
    if (isHourInHalfOpenRange(hour, config.chime_active_start_hour, config.chime_active_end_hour)) {
        return true;
    }
    return config.chime_active_start_hour_2 != config.chime_active_end_hour_2 &&
           isHourInHalfOpenRange(hour, config.chime_active_start_hour_2, config.chime_active_end_hour_2);
}

static void scheduleChime(PendingChimeType type, uint8_t repeats, uint8_t thenHourly = 0) {
    if (type == PendingChimeType::None || repeats == 0) {
        return;
    }

    if (pendingChime.repeatsRemaining != 0) {
        Console.println("[AUDIO][BELL] Предыдущая серия ещё не завершена, новая заменяет старую");
    }

    pendingChime.type = type;
    pendingChime.repeatsRemaining = repeats;
    pendingChime.thenHourly = thenHourly;
    Console.printf("[AUDIO][BELL] Запланировано: type=%s, repeats=%u\n",
                  type == PendingChimeType::Hourly ? "hourly_bell" : type == PendingChimeType::Quarter ? "quarter" : "noon",
                  static_cast<unsigned>(repeats));
}

} // namespace

void chimeSchedulerReset() {
    pendingChime.type = PendingChimeType::None;
    pendingChime.repeatsRemaining = 0;
    pendingChime.thenHourly = 0;
    lastChimeQuarterMarker = -1;
}

bool chimeSchedulerIsBusy() {
    return pendingChime.type != PendingChimeType::None && pendingChime.repeatsRemaining > 0;
}

void chimeSchedulerCancel() {
    if (pendingChime.type != PendingChimeType::None) {
        Console.println("[AUDIO][BELL] Серия боя снята: начался другой звук");
    }
    pendingChime.type = PendingChimeType::None;
    pendingChime.repeatsRemaining = 0;
    pendingChime.thenHourly = 0;
}

void chimeSchedulerService() {
    if (pendingChime.repeatsRemaining == 0 || pendingChime.type == PendingChimeType::None) {
        return;
    }

    if (!platformGetCapabilities().sound_enabled) {
        pendingChime.type = PendingChimeType::None;
        pendingChime.repeatsRemaining = 0;
        Console.println("[AUDIO][BELL] Пропуск: аудио отключено");
        return;
    }

    if (!audioTaskIsRunning()) {
        audioTaskStart();
    }

    // Команда ещё в очереди аудио — флаг «играет» поднимется не сразу: ждём паузу между ударами,
    // иначе две фразы стартуют разом и одна глушит другую
    static uint32_t lastStartMs = 0;
    if (audioIsPlaying() || millis() - lastStartMs < 500) {
        return;
    }

    bool started = false;
    if (pendingChime.type == PendingChimeType::Hourly) {
        started = audioPlayChimeHourlyBell();
    } else if (pendingChime.type == PendingChimeType::Quarter) {
        started = audioPlayChimeQuarter();
    } else if (pendingChime.type == PendingChimeType::Noon) {
        started = audioPlayChimeNoon();
        if (!started) {   // мелодия не выбрана или нет файла — 12 ударов выбранного боя
            pendingChime.type = PendingChimeType::Hourly;
            pendingChime.repeatsRemaining = 12;
            return;
        }
    }

    if (started) {
        lastStartMs = millis();
        if (pendingChime.repeatsRemaining > 0) {
            pendingChime.repeatsRemaining--;
        }
        if (pendingChime.repeatsRemaining == 0) {
            if (pendingChime.thenHourly > 0) {   // четыре четверти отыграли — бьём часы
                pendingChime.type = PendingChimeType::Hourly;
                pendingChime.repeatsRemaining = pendingChime.thenHourly;
                pendingChime.thenHourly = 0;
            } else {
                pendingChime.type = PendingChimeType::None;
            }
        }
    } else {
        Console.println("\n[AUDIO][BELL][WARN] Не удалось запустить воспроизведение, серия отменена");
        pendingChime.type = PendingChimeType::None;
        pendingChime.repeatsRemaining = 0;
    }
}

void chimeSchedulerOnTick(const tm& localTm) {
    if (config.vacation) return;   // режим отпуска: бой молчит
    // Первые 10 с четверти, а не только секунда 00: если цикл был занят и тик 00 пропал, бой не теряется.
    // Повтор в ту же четверть отсекает quarterMarker ниже.
    const bool quarterBoundary = (localTm.tm_sec < 10) && ((localTm.tm_min % 15) == 0);
    if (!quarterBoundary) {
        return;
    }

    const int32_t quarterMarker = (localTm.tm_yday * 24 * 4) + (localTm.tm_hour * 4) + (localTm.tm_min / 15);
    if (quarterMarker == lastChimeQuarterMarker) {
        return;
    }
    lastChimeQuarterMarker = quarterMarker;

    const uint8_t chimeMode = config.chimes_per_hour;
    const bool chimeEnabled = (chimeMode == 1 || chimeMode == 2 || chimeMode == 4 || chimeMode == 12);
    const bool chimeWindowActive = isBellActiveBySchedule(localTm);
    if (!chimeEnabled || !chimeWindowActive) {
        return;
    }
    if (alarmIsRinging()) {   // будильник важнее боя
        Console.println("[AUDIO][BELL] Пропуск: звенит будильник");
        return;
    }

    // Классический бой:
    //   часовой     — только N ударов в :00;
    //   получасовой — 1 фраза четвертного боя в :30, в :00 только N ударов (без доп. ударов, чтобы
    //                 2:00 не звучало как 4 удара);
    //   четвертной  — фраза четверти 1/2/3 раза в :15/:30/:45, в :00 — 4 фразы, затем N ударов.
    //   12-часовой  — только в 00:00 и 12:00: отдельная мелодия (без неё — 12 ударов).
    // N — по 12-часовой шкале (18:00 — 6 ударов, 00:00 — 12).
    if (chimeMode == 12) {
        if (localTm.tm_min == 0 && (localTm.tm_hour == 0 || localTm.tm_hour == 12)) {
            scheduleChime(PendingChimeType::Noon, 1);
        }
        return;
    }
    if (localTm.tm_min == 0) {
        uint8_t hour12 = static_cast<uint8_t>(localTm.tm_hour % 12);
        if (hour12 == 0) hour12 = 12;
        if (chimeMode == 4) {
            scheduleChime(PendingChimeType::Quarter, 4, hour12);
        } else {
            scheduleChime(PendingChimeType::Hourly, hour12);
        }
        return;
    }

    if (chimeMode == 2 && localTm.tm_min == 30) {
        scheduleChime(PendingChimeType::Quarter, 1);
        return;
    }

    if (chimeMode == 4) {
        if (localTm.tm_min == 15) {
            scheduleChime(PendingChimeType::Quarter, 1);
        } else if (localTm.tm_min == 30) {
            scheduleChime(PendingChimeType::Quarter, 2);
        } else if (localTm.tm_min == 45) {
            scheduleChime(PendingChimeType::Quarter, 3);
        }
    }
}

uint8_t chimeSchedulerPreviewNextHour(const tm& localTm) {
    // Как на ближайшей отметке :00 — без проверки окна активности (это прослушивание)
    uint8_t hour12 = static_cast<uint8_t>((localTm.tm_hour + 1) % 12);
    if (hour12 == 0) hour12 = 12;
    if (config.chimes_per_hour == 12) {   // 12-часовой: мелодия полудня/полуночи
        scheduleChime(PendingChimeType::Noon, 1);
        return 12;
    }
    if (config.chimes_per_hour == 4) {
        scheduleChime(PendingChimeType::Quarter, 4, hour12);
    } else {
        scheduleChime(PendingChimeType::Hourly, hour12);
    }
    return hour12;
}

void chimeSchedulerPreviewNoon() {
    scheduleChime(PendingChimeType::Noon, 1);
}

bool bellSchedulerIsEnabled() {
    const uint8_t chimeMode = config.chimes_per_hour;
    return (chimeMode == 1 || chimeMode == 2 || chimeMode == 4 || chimeMode == 12);
}

bool bellSchedulerIsWindowActive(const tm& localTm) {
    return isBellActiveBySchedule(localTm);
}

bool bellSchedulerIsActiveNow(const tm& localTm) {
    return bellSchedulerIsEnabled() && bellSchedulerIsWindowActive(localTm);
}
