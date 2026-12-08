#include "console_io.h"
#include "led_strip.h"
#include <Arduino.h>
#include "config.h"
#include "hardware.h"
#include "command_handler.h"
#include "menu/menu_manager.h"  
#include "time_utils.h"
#include "alarm_handler.h"
#include "audio_task.h"
#include "chime_scheduler.h"
#include "light_sensor.h"
#include "lamp_counter.h"
#include "rtc_calibration.h"
#include "boot_reset.h"
#include <esp_task_wdt.h>
#include "brightness_control.h"
#include "motion_sensor.h"
#include "ota_manager.h"
#include "display/display_manager.h"
#include "display/nixie_6_spi.h"
#include "input_handler.h"
#include "platform_profile.h"
#include "runtime_counter.h"
#include "net_manager.h"
#include "event_log.h"
#include "diag.h"
#include "fw_signature.h"
#include "web_server.h"
#include "console.h"
#include <esp_system.h>

// Ядро Arduino по умолчанию сразу помечает прошивку рабочей. Подтверждаем сами —
// в otaConfirmRunningImage(), после опознавания изделия (откат при неудаче).
extern "C" bool verifyRollbackLater() { return true; }

static bool sqwFailed = false;
extern bool printEnabled;
DisplayManager displayManager;
static bool displayEditMode = false;
static TaskHandle_t g_displayRefreshTaskHandle = nullptr;
static volatile bool g_powerFailDetected = false;
static volatile bool g_powerFailIrqPending = false;
static volatile uint32_t g_powerFailIrqMicros = 0;
static volatile uint32_t g_powerFailConfirmedMicros = 0;
static bool g_powerFailHandled = false;
static constexpr uint32_t POWER_FAIL_FILTER_MS = 30;

static bool isAntiPoisonActive();
static void goodnightCancel();
static void handlePowerFailExitScenario();
static constexpr uint32_t kMaxCatchUpTicks = 8;   // секунд, которые догоняем тиками, а не сверкой

static void IRAM_ATTR onPowerFailInterrupt() {
    g_powerFailIrqMicros = micros();
    g_powerFailIrqPending = true;
}

static void onOtaTransferStartDisplayMarker() {
    if (!displayManager.supportsSoftTransition()) {
        return;
    }

    setDisplayOutputEnabled(true);
    displayManager.showOtaTransferStartMarker();
}

// Такт вывода кадров при яркости < 100% и плавной смене цифр: 2 кГц (раз в 500 мкс) от аппаратного
// таймера, прерывание — на ядре 1 (там же задача вывода). Прежний esp_timer работал через свою задачу
// на ядре 0 и запаздывал вместе с WiFi: при опросе из веба промежутки до 3 мс — лампы на малой
// яркости заметно мигали. vTaskDelay(1) давал только 1 кГц и дрожал вместе с тиком системы.
static constexpr uint32_t DISPLAY_FAST_PERIOD_US = 500;
static hw_timer_t* g_displayTickTimer = nullptr;

static void IRAM_ATTR onDisplayTick() {
    BaseType_t woken = pdFALSE;
    if (g_displayRefreshTaskHandle) vTaskNotifyGiveFromISR(g_displayRefreshTaskHandle, &woken);
    if (woken) portYIELD_FROM_ISR();
}

// Аппаратный таймер заводим из задачи вывода: прерывание достаётся ядру, на котором его подключили
static void startDisplayTickTimer() {
    g_displayTickTimer = timerBegin(3, 80, true);   // 80 МГц / 80 = 1 МГц
    if (!g_displayTickTimer) return;
    timerAttachInterrupt(g_displayTickTimer, &onDisplayTick, true);
    timerAlarmWrite(g_displayTickTimer, DISPLAY_FAST_PERIOD_US, true);
    timerAlarmEnable(g_displayTickTimer);
}

// Быстрый такт: ждём следующего тика таймера (2 кГц). Если таймер не завёлся — как раньше, 1 мс.
static void waitFastTick() {
    if (g_displayTickTimer) {
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(2));
    } else {
        vTaskDelay(pdMS_TO_TICKS(1));
    }
}

static void displayRefreshTask(void* param) {
    (void)param;
    startDisplayTickTimer();
    if (!g_displayTickTimer) Console.println("\n[DISP][WARN] display tick timer failed, 1 kHz fallback");

    while (true) {
        diagBeat(BEAT_DISPLAY);
        // OTA-передача имеет высший приоритет.
        if (otaIsBusy()) {
            vTaskDelay(pdMS_TO_TICKS(20));
            continue;
        }

        const uint32_t nowMs = millis();
        // 1) Высокочастотное обслуживание анимации soft-transition
        // только пока реально показывается время.
        const bool allowSoftTransitionNow = displayManager.supportsSoftTransition() &&
                            isDisplayOutputEnabled() &&
                                            displayManager.isTimeViewActive() &&
                                            !isAntiPoisonActive();
        if (allowSoftTransitionNow) {
            displayManager.serviceAnimations(nowMs);
        } else {
            // Жёстко гасим остатки анимации вне режима отображения времени.
            displayManager.stopAnimations();
            // Яркость < 100% (вывод кадрами) нужна на любом экране, кроме антиотравления
            if (isDisplayOutputEnabled() && !isAntiPoisonActive()) {
                displayManager.serviceAnimations(nowMs);
            }
        }

        // 2) Во время sync подстраховываем периодический апдейт времени,
        // чтобы индикация не "подвисала" из-за сетевой активности.
        if (isSyncInProgress() && isDisplayOutputEnabled() && !isAntiPoisonActive()) {
            const time_t utcNow = getCurrentUTCTime();
            const time_t localNow = utcToLocal(utcNow);
            tm localTm{};
            gmtime_r(&localNow, &localTm);

            displayManager.updateFromLocalTime(localTm,
                                               nowMs,
                                               config.alarm1.hour, config.alarm1.minute,
                                               config.alarm2.hour, config.alarm2.minute);
            if (displayManager.hasActiveAnimation()) {
                waitFastTick();
            } else {
                vTaskDelay(pdMS_TO_TICKS(20));
            }
            continue;
        }

        // 3) В обычном режиме: если есть анимация или яркость < 100% — сервис 2 кГц,
        // иначе спим дольше для экономии CPU.
        if (displayManager.needsFastService()) {
            waitFastTick();
        } else {
            vTaskDelay(pdMS_TO_TICKS(20));
        }
    }
}

static const char* resetReasonText(esp_reset_reason_t reason) {
    switch (reason) {
        case ESP_RST_UNKNOWN:   return "UNKNOWN";
        case ESP_RST_POWERON:   return "POWERON";
        case ESP_RST_EXT:       return "EXTERNAL";
        case ESP_RST_SW:        return "SOFTWARE";
        case ESP_RST_PANIC:     return "PANIC";
        case ESP_RST_INT_WDT:   return "INT_WDT";
        case ESP_RST_TASK_WDT:  return "TASK_WDT";
        case ESP_RST_WDT:       return "WDT";
        case ESP_RST_DEEPSLEEP: return "DEEPSLEEP";
        case ESP_RST_BROWNOUT:  return "BROWNOUT";
        case ESP_RST_SDIO:      return "SDIO";
        default:                return "UNMAPPED";
    }
}

static void stopCathodesAntiPoisonProcedure(const char* reason = nullptr) {
    if (!displayManager.isAntiPoisonActive()) {
        return;
    }

    displayManager.stopAntiPoison();

    if (reason && reason[0] != '\0') {
        Console.printf("[ANTIPOISON] Остановлено: %s\n", reason);
    }
}

// Лампы горят / погашены. Расписание сверяется на смене минуты и сразу, когда меняется его ответ
// (правка интервалов в вебе применяется в ту же секунду). Действия пользователя — сразу.
// Включение питания в часы сна: лампы горят 5 с, затем плавно гаснут — без антиотравления
// (часы только включили, перебирать цифры незачем). Первая смена минуты сон не запускает.
static constexpr uint32_t kBootShowMs = 5000;
static bool g_bootMinuteDone = false;   // старт обработан (показ 5 с прошёл или лампы и так по расписанию)
static bool g_bootHold = false;         // идут 5 с показа после включения
static uint32_t g_bootHoldUntilMs = 0;
static bool g_bootFade = false;         // затухание после показа при включении
static bool g_lampsOn = true;
static int g_lampsMinute = -1;
static bool g_motionWake = false;     // лампы горят по датчику движения (см. displayMotionSeen)
static uint32_t g_motionUntilMs = 0;
static bool g_motionFade = false;     // уход в сон после движения: сразу затухание
static bool g_lampsSchedPrev = true;   // расписание/пользователь на прошлом тике: правку расписания применяем сразу

static tm currentLocalTm() {
    const time_t localNow = utcToLocal(getCurrentUTCTime());
    tm localTm{};
    gmtime_r(&localNow, &localTm);
    return localTm;
}

// Зажечь погашенные лампы сразу, не дожидаясь секундного тика: сначала свежее время (без плавной
// смены со старого кадра), потом снять гашение и включить выходы
static void lightLampsNow(const tm& localTm) {
    displayManager.updateFromLocalTime(localTm, millis(),
                                       config.alarm1.hour, config.alarm1.minute,
                                       config.alarm2.hour, config.alarm2.minute);
    displayManager.stopAnimations();
    displayManager.setBlanked(false);
    setDisplayOutputEnabled(true);
}

// Действие пользователя будит погашенные лампы до начала следующего интервала активности
// (пропуск текущего интервала сна). Возвращает true, если лампы были погашены.
bool displayWakeByUser(const char* source) {
    if (config.vacation) return false;   // режим отпуска выключают отдельно (vacationSet)
    const tm localTm = currentLocalTm();
    if (displayManager.isSleepOverrideActive() || displayManager.isDisplayActiveBySchedule(localTm)) {
        return false;
    }
    displayManager.triggerSleepOverrideIfNeeded(localTm);
    goodnightCancel();
    g_bootHold = false;   // разбудили во время показа после включения — дальше как обычное включение
    g_bootMinuteDone = true;
    g_lampsOn = true;
    lightLampsNow(localTm);
    Console.printf("\n[DISP] Лампы включены (%s) до следующего интервала активности\n", source);
    return true;
}

void displayReturnToSchedule() {
    if (displayMotionSecondsLeft() >= 0) {
        g_motionWake = false;
        g_lampsOn = displayManager.isDisplayActiveBySchedule(currentLocalTm());
        Console.println("\n[DISP] Включение по движению снято: гашение по расписанию");
    } else if (displayManager.isSleepOverrideActive()) {
        displayManager.clearSleepOverride();
        g_lampsOn = displayManager.isDisplayActiveBySchedule(currentLocalTm());
        Console.println("\n[DISP] Ручное включение снято: гашение по расписанию");
    } else {
        Console.println("\n[DISP] Дисплей и так работает по расписанию");
    }
}

// Показ подсветки: в вебе крутят яркость/цвет ленты, а лампы погашены — лампы и лента горят
// ещё 5 с после последнего изменения, затем снова гаснут.
static uint32_t g_previewUntilMs = 0;
static bool g_previewOn = false;
static constexpr uint32_t kLedPreviewMs = 5000;
static bool previewActive() { return g_previewOn && static_cast<int32_t>(g_previewUntilMs - millis()) > 0; }

void displayPreviewBacklight() {
    if (config.vacation) return;
    if (g_lampsOn || alarmWantsLamps()) return;   // лампы и так горят
    g_previewUntilMs = millis() + kLedPreviewMs;
    if (!g_previewOn) {
        g_previewOn = true;
        if (!isDisplayOutputEnabled() && !bootResetPrompting()) lightLampsNow(currentLocalTm());
        Console.println("\n[DISP] Лампы включены на 5 с: настройка подсветки");
    }
}

// Уход в сон по расписанию: не гасить резко, а антиотравление (лампы работали), затем плавно
// до минимальной яркости и только потом погасить. Включение — сразу, без антиотравления.
enum class Goodnight : uint8_t { Off, AntiPoison, Fade };
static Goodnight g_goodnight = Goodnight::Off;

static void goodnightCancel() {
    if (g_goodnight == Goodnight::Off) return;
    if (isAntiPoisonActive()) stopCathodesAntiPoisonProcedure("отмена ухода в сон");
    brightnessDimForSleep(false);
    g_goodnight = Goodnight::Off;
    g_bootFade = false;
}

bool displayLampsOn() {
    if (config.vacation) return false;   // режим отпуска: лампы и подсветка не горят ни по чему
    return g_lampsOn || alarmWantsLamps() || previewActive();
}
bool displayPreviewOn() { return !g_lampsOn && !alarmWantsLamps() && previewActive(); }
bool displayGoingToSleep() { return g_goodnight != Goodnight::Off && !g_bootFade; }
bool displayBootShow() { return g_bootHold || g_bootFade; }

// Датчик движения: погашенные по расписанию лампы горят config.motion_minutes после последнего
// движения (MOTION_MIN_CYCLE — до следующего интервала активности, как ручное включение).
// Обратно — плавное затухание без антиотравления: лампы горели недолго.
// В журнал пишется только включение ламп и их уход в сон, а не каждое срабатывание датчика.
static bool motionWakeActive() {
    return g_motionWake && static_cast<int32_t>(g_motionUntilMs - millis()) > 0;
}

// Режим отпуска: часы идут и синхронизируются, но лампы, подсветка, звук и датчики выключены.
// Включается из веба или командой vac on, выключается кнопкой/энкодером или из веба — не датчиком.
static bool stopSoundByUser(const char* source);
bool vacationActive() { return config.vacation != 0; }

void vacationSet(bool on, const char* source) {
    if (vacationActive() == on) return;
    config.vacation = on ? 1 : 0;
    saveConfig();
    goodnightCancel();
    g_motionWake = false;
    g_motionFade = false;
    g_bootHold = false;
    g_bootMinuteDone = true;
    g_previewOn = false;
    if (on) {
        stopSoundByUser(source);
        if (isAntiPoisonActive()) stopCathodesAntiPoisonProcedure("режим отпуска");
        displayManager.clearSleepOverride();
        Console.printf("\n[VAC] Режим отпуска включён (%s): лампы, подсветка, звук и датчики выключены\n", source);
        return;
    }
    Console.printf("\n[VAC] Режим отпуска выключен (%s)\n", source);
    const tm localTm = currentLocalTm();
    g_lampsOn = displayManager.isDisplayActiveBySchedule(localTm);
    if (g_lampsOn) lightLampsNow(localTm);
    else displayWakeByUser(source);   // вернулись ночью — лампы горят до следующего интервала
}

int32_t displayMotionSecondsLeft() {
    if (!g_motionWake) return -1;
    const int32_t ms = static_cast<int32_t>(g_motionUntilMs - millis());
    return ms > 0 ? (ms + 999) / 1000 : 0;
}

void displayMotionSeen() {
    const uint8_t m = config.motion_minutes;
    if (m == 0 || config.vacation) return;
    if (g_motionWake) {   // ещё горят по движению — продлеваем от последнего движения
        g_motionUntilMs = millis() + static_cast<uint32_t>(m) * 60000UL;
        return;
    }
    if (bootResetPrompting()) return;
    const tm localTm = currentLocalTm();
    if (displayManager.isDisplayActiveNow(localTm)) return;   // горят по расписанию или включены вручную
    if (m == MOTION_MIN_CYCLE) {
        displayWakeByUser("датчик движения");
        return;
    }
    g_motionWake = true;
    g_motionFade = false;
    g_motionUntilMs = millis() + static_cast<uint32_t>(m) * 60000UL;
    goodnightCancel();
    g_bootHold = false;
    g_bootMinuteDone = true;
    g_lampsOn = true;
    lightLampsNow(localTm);
    Console.printf("\n[PIR] Движение: лампы включены на %u мин\n", m);
}

void displaySleepState(bool& scheduleActive, bool& userWake) {
    const tm localTm = currentLocalTm();
    scheduleActive = displayManager.isDisplayActiveBySchedule(localTm);
    userWake = displayManager.isSleepOverrideActive();
}

static void printRuntimeStateSnapshot() {
    const time_t utcNow = getCurrentUTCTime();
    const time_t localNow = utcToLocal(utcNow);
    tm localTm{};
    gmtime_r(&localNow, &localTm);

    const bool displayActiveNow = displayManager.isDisplayActiveNow(localTm);
    const bool bellEnabled = bellSchedulerIsEnabled();
    const bool bellWindowActive = bellSchedulerIsWindowActive(localTm);
    char displayIntervalsCurrent[40] = {0};
    char displayIntervalsWorkdays[40] = {0};
    char displayIntervalsHolidays[40] = {0};
    displayManager.formatDisplayActivityIntervalsForCurrentDay(localTm,
                                                               displayIntervalsCurrent,
                                                               sizeof(displayIntervalsCurrent));
    displayManager.formatDisplayActivityIntervalsForWorkdays(displayIntervalsWorkdays,
                                                             sizeof(displayIntervalsWorkdays));
    displayManager.formatDisplayActivityIntervalsForHolidays(displayIntervalsHolidays,
                                                             sizeof(displayIntervalsHolidays));

    Console.print("\nТекущее состояние часов:");
    Console.printf("\n[DISP] %s", displayActiveNow ? "Дисплей активен" : "Режим сна для дисплея (дисплей неактивен)");
    Console.printf("\n[DISP] Текущее время активности дисплея: %s", displayIntervalsCurrent);
    Console.printf("\n[DISP] Настройка будни: %s", displayIntervalsWorkdays);
    Console.printf("\n[DISP] Настройка выходные: %s", displayIntervalsHolidays);

    Console.printf("\n[BELL] %s", bellEnabled ? "Бой включен в настройках" : "Бой отключен в настройках");
    if (bellEnabled) {
        if (bellWindowActive) {
            char bell[32];
            formatBellIntervals(bell, sizeof(bell));
            Console.printf("\n[BELL] Время активности боя: %s", bell);
        } else {
            char bell[32];
            formatBellIntervals(bell, sizeof(bell));
            Console.printf("\n[BELL] Активен режим тишины - бой не активен в данное время (окно %s)", bell);
        }
    }
}

static bool isAntiPoisonActive() {
    return displayManager.isAntiPoisonActive();
}

static bool startCathodesAntiPoisonProcedure() {
    const bool started = displayManager.startAntiPoison();
    if (started) {
        Console.println("Kathodes anti-poison procedure started");
    }
    return started;
}

static bool ensureDisplayActiveForManualAntiPoison() {
    if (config.vacation) {
        Console.println("[ANTIPOISON] Режим отпуска: лампы выключены");
        return false;
    }
    const time_t utcNow = getCurrentUTCTime();
    const time_t localNow = utcToLocal(utcNow);
    tm localTm{};
    gmtime_r(&localNow, &localTm);

    const bool displayActiveNow = displayManager.isDisplayActiveNow(localTm);
    if (!displayActiveNow) {
        displayManager.triggerSleepOverrideIfNeeded(localTm);
        Console.println("[ANTIPOISON] Ручной запуск: выхожу из режима гашения дисплея");
    }

    if (!isDisplayOutputEnabled()) {
        setDisplayOutputEnabled(true);
    }

    return true;
}

static void serviceCathodesAntiPoisonProcedure(uint32_t nowMs) {
    if (!displayManager.isAntiPoisonActive()) {
        return;
    }

    displayManager.serviceAntiPoison(nowMs);
    if (!displayManager.isAntiPoisonActive()) {
        Console.println("Kathodes anti-poison procedure ended");
    }
}

void runAntiPoisonNow() {
    if (!displayManager.supportsAntiPoison()) {
        Console.println("[ANTIPOISON] Пропущено: режим не Nixie");
        return;
    }
    if (!ensureDisplayActiveForManualAntiPoison()) {
        Console.println("[ANTIPOISON] Ручной запуск невозможен: дисплей не активирован");
        return;
    }
    if (!startCathodesAntiPoisonProcedure()) {
        Console.println("[ANTIPOISON] Процедура уже выполняется");
    }
}

void processSecondTick();

static void processSecondTicksByMillis(unsigned long currentMillis, unsigned long& lastSecondCheck) {
    if (lastSecondCheck == 0) {
        lastSecondCheck = currentMillis;
        return;
    }

    const unsigned long elapsed = currentMillis - lastSecondCheck;
    if (elapsed < 1000) {
        return;
    }

    uint32_t ticksToRun = elapsed / 1000;
    // Пропущенные секунды прогоняем по одной (секунда 00 — будильник, бой — не теряется).
    // Стояли слишком долго — берём опорное время заново из активного источника.
    if (ticksToRun > kMaxCatchUpTicks) {
        requestTimeTickResync();
        ticksToRun = 1;
    } else if (ticksToRun > 1 && timeTickResyncPending()) {
        ticksToRun = 1;   // тик перечитает время сам; лишние тики увели бы часы вперёд
    }

    for (uint32_t i = 0; i < ticksToRun; ++i) {
        processSecondTick();
    }

    lastSecondCheck += ticksToRun * 1000;
    if (currentMillis - lastSecondCheck > 5000) {
        lastSecondCheck = currentMillis;
    }
}

static void handleDisplayButtonAction(uint8_t buttonEvent) {
    const PlatformCapabilities& caps = platformGetCapabilities();
    if (!caps.controls_enabled || !caps.button_enabled) {
        return;
    }

    if (!caps.display_navigation_enabled) {
        return;
    }

    switch (buttonEvent) {
        case BUTTON_PRESSED:
            displayManager.handleAction(DisplayAction::NextMainView);
            break;
        case BUTTON_LONG:
            displayManager.handleAction(DisplayAction::NextAuxView);
            break;
        case BUTTON_VERY_LONG:
            if (displayEditMode) {
                displayManager.handleAction(DisplayAction::ExitEditMode);
                displayEditMode = false;
            } else {
                displayManager.handleAction(DisplayAction::EnterEditMode);
                displayEditMode = true;
            }
            break;
        default:
            break;
    }
}

// Любой звук (будильник, бой, приветствие, мелодия) — первое нажатие кнопки или поворот
// энкодера только глушит его: быстро отменить звук рукой, например во время разговора
static bool stopSoundByUser(const char* source) {
    if (alarmIsActive()) {
        alarmStopRinging();
        return true;
    }
    if (audioIsPlaying() || chimeSchedulerIsBusy()) {
        chimeSchedulerCancel();
        audioStopPlayback();
        Console.printf("\n[AUDIO] Звук остановлен (%s)\n", source);
        return true;
    }
    return false;
}

// Нажатие, которое заглушило звук или зажгло лампы, на этом кончается: удержание той же кнопки
// дальше ничего не делает (иначе спросонья «прижал» — и лампы остались гореть)
static bool consumeButtonEvent(uint8_t buttonEvent, bool& consumed) {
    if (buttonEvent == BUTTON_PRESSED) consumed = false;
    if (consumed) return true;
    if (vacationActive()) {   // режим отпуска: любое нажатие только выводит из него
        if (buttonEvent == BUTTON_PRESSED) vacationSet(false, "кнопка");
        consumed = true;
        return true;
    }
    // Звенит будильник или играет любой звук — кнопка только глушит его; на погашенных лампах —
    // только будит их. Будильник во время сна: первое нажатие — тишина (лампы горят ещё 15 с),
    // второе — лампы остаются до следующего интервала активности
    consumed = stopSoundByUser("кнопка") || displayWakeByUser("кнопка");
    return consumed;
}

static void onButtonEvent(uint8_t buttonEvent) {
    static bool consumed = false;
    if (consumeButtonEvent(buttonEvent, consumed)) return;
    handleDisplayButtonAction(buttonEvent);
}

static void onAlarmButtonEvent(uint8_t buttonEvent) {
    static bool consumed = false;
    if (consumeButtonEvent(buttonEvent, consumed)) return;
    handleDisplayButtonAction(buttonEvent);

    switch (buttonEvent) {
        case BUTTON_PRESSED:
            Console.printf("\n[ALARM_BTN] Short press - %s active\n", displayManager.activeViewName());
            break;
        case BUTTON_LONG:
            Console.printf("\n[ALARM_BTN] Long press (1s) - %s active\n", displayManager.activeViewName());
            break;
        case BUTTON_VERY_LONG:
            Console.printf("\n[ALARM_BTN] Very long press (3s) - %s active\n", displayManager.activeViewName());
            break;
        default:
            break;
    }
}

static void onEncoderEvent(int32_t delta, int32_t position) {
    (void)position;

    if (vacationActive()) { vacationSet(false, "энкодер"); return; }
    if (stopSoundByUser("энкодер")) return;
    if (displayWakeByUser("энкодер")) return;

    const PlatformCapabilities& caps = platformGetCapabilities();
    if (!caps.controls_enabled || !caps.encoder_enabled) {
        return;
    }

    if (!caps.display_navigation_enabled) {
        return;
    }

    if (delta > 0) {
        displayManager.handleAction(DisplayAction::NextMainView);
    } else if (delta < 0) {
        displayManager.handleAction(DisplayAction::NextAuxView);
    }
}

void setup() {
    diagBootInit();
    // При включении ждём 2 с, чтобы терминал USB успел подключиться и увидел старт. После сбоя
    // или программной перезагрузки не ждём: часы должны вернуть время на лампы как можно быстрее.
    if (!diagWarmBoot()) delay(2000);
    initHardware();
    const esp_reset_reason_t rr = esp_reset_reason();
    Console.printf("\n[BOOT] %s %s (сборка %s)", FW_PRODUCT_CODE, FW_VERSION_STR, FW_VERSION_FULL);
    Console.printf("\n[BOOT] reset reason: %s", resetReasonText(rr));
    eventLogInit();   // аварийная перезагрузка — в журнал ошибок
    if (diagDegraded()) {
        Console.print("\n[BOOT][ERR] Несколько аварийных сбросов подряд — щадящий режим: звук и датчики "
                      "не запускаются до перезагрузки (время, лампы, веб и обновление работают)");
    }
    initConfiguration();
    runtimeCounterInit();
    lampCounterInit();
    // Опознавание изделия: идентичность из защищённой NVM -> профиль -> аппаратная конфигурация.
    // Без профиля — безопасный режим (COMPATIBILITY §5, P3; MEMORY_PROTECTION §4 п. 4).
    identityInit();
    platformResolveProfile();
    nixie6SetTransitionDurationMs(config.soft_transition_ms);
    netInit();   // WiFi постоянно: подключение в фоне или точка доступа
    webInit();   // веб-интерфейс: http://nixie-xxxx.local/
    nixie6SetBrightnessPermille(0);   // лампы тёмные, пока не измерен свет (brightnessSnap ниже)
    displayManager.begin();
    initNTPClient();
    checkTimeSource(); 
    if (!diagDegraded()) {   // щадящий режим: без датчиков
        motionInit();        // датчик движения: включает погашенные лампы
        lightSensorInit();   // VEML7700 на той же шине I2C; нет — работаем без него
    }
    lightSensorReadNow();
    brightnessSnap();    // лампы сразу на яркости по освещённости (нет датчика — 100%)
    rtcCalInit();        // подстройка хода DS3231 по NTP (Aging)
    printDS3231Temperature();
    printESP32Temperature();

    otaSetTransferStartCallback(onOtaTransferStartDisplayMarker);
    otaInit();
    
    if (platformGetCapabilities().encoder_enabled) {
        initEncoderHardware();
    } else {
        Console.print("\n[INPUT] Энкодер отключён профилем платы: только кнопка");
    }
    initInputHandler();
    bootResetInit();     // BOOT после старта: сброс сети и пароля
    setButtonCallback(onButtonEvent);
    setAlarmButtonCallback(onAlarmButtonEvent);
    setEncoderCallback(onEncoderEvent);

    // Сторож основного цикла: 30 с без прохода loop() — перезагрузка (причина пишется в журнал ошибок).
    // Кормится каждым проходом loop(), а не секундным SQW: его может и не быть. Долгие операции
    // (приём файлов и прошивки, ожидание ввода в терминале) кормят сторожа сами.
    esp_task_wdt_init(30, true);
    esp_task_wdt_add(NULL);
    Console.print("\n[WDT] Сторож основного цикла: 30 с");

    pinMode(POWER_FAIL_PIN, INPUT_PULLUP);
    attachInterrupt(digitalPinToInterrupt(POWER_FAIL_PIN), onPowerFailInterrupt, FALLING);
    Console.printf("\n[PWR] IRQ detector initialized on GPIO %u (FALLING)", static_cast<unsigned>(POWER_FAIL_PIN));

    if (g_displayRefreshTaskHandle == nullptr) {
        BaseType_t taskOk = xTaskCreatePinnedToCore(
            displayRefreshTask,
            "disp_refresh",
            4096,
            nullptr,
            5,   // выше loop(), звука (1) и всего остального на ядре 1: вывод на лампы не ждёт
            &g_displayRefreshTaskHandle,
            1  // Ядро 1: WiFi, веб-стек и синхронизация времени — на ядре 0
        );

        if (taskOk == pdPASS) {
            Console.println("\n[DISP] Display refresh task started (core=1, prio=5, hw timer 2 kHz)");
        } else {
            Console.println("\n[DISP][WARN] Failed to start display refresh task");
            g_displayRefreshTaskHandle = nullptr;
        }
    }

        printRuntimeStateSnapshot();
    
    // Синхронизация при включении: с учётом режима Wi-Fi; если сеть ещё не подключилась —
    // выполнится сразу после подключения
    netRequestTimeSync();

    if (platformGetCapabilities().sound_enabled) {
        audioTaskStart();
    } else {
        Console.print("\n[AUDIO] Подсистема отключена, audioTask не запущена");
    }

    otaConfirmRunningImage();   // опознавание изделия; подтверждение — после 2 мин работы
    fwSignatureStart();         // подпись своего образа — в фоне, через 15 с

    Console.print("\n\n=== Система готова ===");
    Console.println("\n\nhelp / ? - Перечень доступных команд");
    // Инициализация меню (флаги уже инициализированы в menu_manager.cpp)
    printEnabled = true;
}

void loop() {
    esp_task_wdt_reset();
    diagLoopTick();
    configSaveService();   // отложенная запись настроек (не во время звука)
    static unsigned long lastSecondCheck = 0;
    static unsigned long lastSQWCheck = 0;
    static bool sqwMonitorArmed = false;
    unsigned long currentMillis = millis();

    if (!g_powerFailDetected && g_powerFailIrqPending) {
        const uint32_t elapsedUs = micros() - g_powerFailIrqMicros;
        if (elapsedUs >= (POWER_FAIL_FILTER_MS * 1000UL)) {
            // Подтверждаем событие только если после фильтра вход стабильно LOW.
            if (digitalRead(POWER_FAIL_PIN) == LOW) {
                g_powerFailConfirmedMicros = micros();
                g_powerFailDetected = true;
            }
            g_powerFailIrqPending = false;
        }
    }

    if (g_powerFailDetected) {
        handlePowerFailExitScenario();
        return;
    }
   
    // Обработка команд
    if (Console.available()) {
        String command = consoleReadLine();
        command.trim();
        handleCommand(command);
    }

    bootResetService();
    otaConfirmService();
    netProcess();
    eventLogProcess();
    diagService();
    webProcess();
    otaProcess();

    // Во время активной OTA-передачи приоритет — сетевой стек/обработчик OTA.
    // Само по себе открытое OTA-окно не должно останавливать индикацию времени.
    if (otaIsBusy()) {
        delay(2);
        return;
    }

    const PlatformCapabilities& caps = platformGetCapabilities();
    if (caps.controls_enabled) {
        processAllInputs();
    }

    if (displayManager.supportsAntiPoison() && !displayManager.isTimeViewActive() && isAntiPoisonActive()) {
        stopCathodesAntiPoisonProcedure("активен не-time экран");
    }

    if (displayManager.supportsAntiPoison() && displayManager.isTimeViewActive()) {
        serviceCathodesAntiPoisonProcedure(currentMillis);
    }
    chimeSchedulerService();
    lightSensorService();
    motionService();
    alarmService();
    // Будильник в период гашения: лампы зажигаются сразу, гаснут по секундному тику
    if (alarmIsActive() && !isDisplayOutputEnabled() && !bootResetPrompting()) {
        lightLampsNow(currentLocalTm());
        Console.println("\n[DISP] Лампы включены на время будильника");
    }
    brightnessService();
    ledStripService();
 
    // === ОБРАБОТКА СЕКУНДНЫХ СОБЫТИЙ ===
    // Работает всегда, чтобы индикация на дисплее оставалась актуальной и в меню.
    // printEnabled управляет только авто-выводом в терминал.
    // Время берём заново: команда выше могла блокировать цикл (например, поиск WiFi для OTA
    // при входе в инженерное меню ~12 с). Со старым значением lastSQWCheck «отставал» на время
    // блокировки, и следующий проход давал ложное «SQW не поступает 5 сек».
    currentMillis = millis();
    if (ds3231_available) {
        if (!sqwMonitorArmed) {
            // DS3231 только что стал доступен: даём окну контроля стартовать от "сейчас",
            // чтобы не получить ложный WARN из-за lastSQWCheck == 0 после загрузки.
            lastSQWCheck = currentMillis;
            sqwFailed = false;
            sqwMonitorArmed = true;
            portENTER_CRITICAL(&timerMux);
            sqwEdgeCount = 0;   // фронты за время запуска не догоняем: первый тик сам прочтёт время
            portEXIT_CRITICAL(&timerMux);
        }

        if (timeUpdatedFromSQW) {
            portENTER_CRITICAL(&timerMux);
            timeUpdatedFromSQW = false;
            uint32_t edges = sqwEdgeCount;
            sqwEdgeCount = 0;
            portEXIT_CRITICAL(&timerMux);
            lastSQWCheck = currentMillis;
            lastSecondCheck = currentMillis;
            sqwFailed = false;
            // Цикл мог стоять (поиск сетей, приём файла, запись во флеш) — за это время пришло
            // несколько фронтов. Каждый фронт — ровно секунда DS3231: прогоняем все тики, чтобы
            // секунда 00 (будильник, бой) не потерялась. Слишком долго стояли — сверяемся с RTC.
            if (edges == 0 || timeTickResyncPending()) edges = 1;   // тик перечитает время сам
            if (edges > kMaxCatchUpTicks) {
                Console.printf("\n[TIME] Цикл стоял %lu с — время сверено с часами реального времени",
                               static_cast<unsigned long>(edges));
                requestTimeTickResync();
                edges = 1;
            }
            for (uint32_t i = 0; i < edges; ++i) processSecondTick();
        }
        else if (!sqwFailed && (currentMillis - lastSQWCheck >= 5000)) {
            sqwFailed = true;
            Console.print("\n[WARN] SQW не поступает 5 сек, переход на millis!");
            diagCount(DIAG_SQW_LOST);
            requestTimeTickResync();
            lastSecondCheck = currentMillis;
            processSecondTick();
        }
        else if (sqwFailed) {
            processSecondTicksByMillis(currentMillis, lastSecondCheck);
        }
    }
    else {
        sqwMonitorArmed = false;
        sqwFailed = false;
        lastSQWCheck = currentMillis;
        processSecondTicksByMillis(currentMillis, lastSecondCheck);
    }
    
    delay(10);
}

// После аварийного сохранения: настоящий провал — питание уходит, и мы просто ждём.
// Короткий провал — питание вернулось: 1 с стабильного уровня на входе детектора -> чистый перезапуск.
// Сторожа кормим: иначе через 30 с он сбросил бы часы и записал ложное «сторож задач».
static void powerFailWaitLoop() {
    uint32_t highSinceMs = 0;
    for (;;) {
        esp_task_wdt_reset();
        delay(100);
        if (digitalRead(POWER_FAIL_PIN) == HIGH) {
            if (highSinceMs == 0) highSinceMs = millis() | 1;
            if (millis() - highSinceMs >= 1000) {
                Console.print("\n[PWR][WARN] Питание вернулось после провала — перезапуск\n");
                configFlush();
                Console.flush();
                delay(50);
                otaConfirmIfPending();   // плановая перезагрузка: эта прошивка рабочая
                ESP.restart();
            }
        } else {
            highSinceMs = 0;
        }
    }
}

static void handlePowerFailExitScenario() {
    if (g_powerFailHandled) {
        powerFailWaitLoop();
    }
    g_powerFailHandled = true;

    const uint32_t shutdownStartUs = micros();
    const uint32_t irqToStartUs = shutdownStartUs - g_powerFailIrqMicros;

    detachInterrupt(digitalPinToInterrupt(POWER_FAIL_PIN));

    const uint32_t unsavedBefore = runtimeCounterGetUnsavedSeconds();
    const uint64_t totalBefore = runtimeCounterGetTotalRunSeconds();

    Console.print("\n\n[PWR][WARN] Провал питания (FALLING IRQ): аварийное сохранение");
    Console.printf("\n[PWR] runtime before save: total=%llu sec, unsaved=%lu sec",
                  static_cast<unsigned long long>(totalBefore),
                  static_cast<unsigned long>(unsavedBefore));

    // 1) Останавливаем/деактивируем подсистемы с фоновыми задачами и активностью
    otaDisable();

    if (g_displayRefreshTaskHandle != nullptr) {
        vTaskDelete(g_displayRefreshTaskHandle);
        g_displayRefreshTaskHandle = nullptr;
        Console.print("\n[PWR] display refresh task stopped");
    }

    if (audioTaskIsRunning()) {
        audioTaskStop();
    }

    if (displayManager.supportsAntiPoison() && isAntiPoisonActive()) {
        stopCathodesAntiPoisonProcedure("power fail");
    }
    displayManager.stopAnimations();
    displayManager.setBlanked(true);
    setDisplayOutputEnabled(false);
    ledStripOff();

    // 2) Отключаем SQW-выход DS3231 для минимизации разряда батареи
    detachInterrupt(digitalPinToInterrupt(SQW_PIN));
    portENTER_CRITICAL(&timerMux);
    timeUpdatedFromSQW = false;
    portEXIT_CRITICAL(&timerMux);

    bool sqwDisabled = false;
    if (rtc && ds3231_available) {
        rtc->writeSqwPinMode(DS3231_OFF);
        rtc->disable32K();
        sqwDisabled = true;
    }

    // 3) Форс-сохранение runtime (более точное, чем периодический автосброс)
    const bool runtimeSaved = runtimeCounterSaveNow();
    const uint64_t totalAfter = runtimeCounterGetTotalRunSeconds();
    const uint32_t unsavedAfter = runtimeCounterGetUnsavedSeconds();

    Console.printf("\n[PWR] DS3231 SQW OFF: %s", sqwDisabled ? "OK" : "SKIPPED");
    Console.printf(runtimeSaved ? "\n[PWR] runtime save: OK" : "\n[PWR][ERR] runtime save: FAIL");
    Console.printf("\n[PWR] runtime after save: total=%llu sec, unsaved=%lu sec",
                  static_cast<unsigned long long>(totalAfter),
                  static_cast<unsigned long>(unsavedAfter));

    const uint32_t shutdownDoneUs = micros();
    const uint32_t irqToDoneUs = shutdownDoneUs - g_powerFailIrqMicros;
    const uint32_t confirmToDoneUs = (g_powerFailConfirmedMicros == 0)
                                         ? 0
                                         : (shutdownDoneUs - g_powerFailConfirmedMicros);

    Console.printf("\n[PWR][TIMING] IRQ->start: %lu us (%.3f ms)",
                  static_cast<unsigned long>(irqToStartUs),
                  irqToStartUs / 1000.0f);
    if (g_powerFailConfirmedMicros != 0) {
        const uint32_t irqToConfirmUs = g_powerFailConfirmedMicros - g_powerFailIrqMicros;
        Console.printf("\n[PWR][TIMING] IRQ->confirm: %lu us (%.3f ms)",
                      static_cast<unsigned long>(irqToConfirmUs),
                      irqToConfirmUs / 1000.0f);
        Console.printf("\n[PWR][TIMING] confirm->done: %lu us (%.3f ms)",
                      static_cast<unsigned long>(confirmToDoneUs),
                      confirmToDoneUs / 1000.0f);
    }
    Console.printf("\n[PWR][TIMING] IRQ->done: %lu us (%.3f ms)",
                  static_cast<unsigned long>(irqToDoneUs),
                  irqToDoneUs / 1000.0f);
    Console.print("\n[PWR] entering terminal loop");
    Console.flush();

    // 4) Ждём: либо питание уйдёт совсем, либо вернётся (тогда перезапуск)
    powerFailWaitLoop();
}

void processSecondTick() {
    static bool tickUtcInitialized = false;
    static bool lastDsState = false;
    static time_t tickUtc = 0;
    static time_t lastFiveMinuteSyncMarkUtc = 0;
    static int32_t lastAntiPoisonHourMarker = -1;
    static bool displayStateInitialized = false;
    static bool prevDisplayShouldBeEnabled = true;
    static bool bellStateInitialized = false;
    static bool prevBellEnabled = false;
    static bool prevBellActive = false;
    const bool timeAdjustedNow = consumeTimeAdjustedFlag();

    // Инициализация/реинициализация базового UTC из активного источника
    if (!tickUtcInitialized || lastDsState != ds3231_available || timeAdjustedNow) {
        tickUtc = getCurrentUTCTime();
        tickUtcInitialized = true;
        lastDsState = ds3231_available;
    } else {
        // Основной режим: считаем секунды локально, без чтения RTC каждую секунду
        tickUtc += 1;
    }

    runtimeCounterOnSecondTick();
    // наработка ламп, приведённая к 100%: горят — прибавляем текущую яркость (антиотравление — полная)
    // подсветка кнопки: горит, пока включён хотя бы один будильник; мигает раз в секунду, пока он звенит
    if (config.vacation) {
        nixie6SetButtonLed(false);   // режим отпуска: ничего не светится
    } else if (alarmIsActive()) {
        nixie6SetButtonLed(tickUtc % 2 == 0);
    } else {
        nixie6SetButtonLed(platformGetCapabilities().alarm_enabled &&
                          (config.alarm1.enabled || (config.alarm2.enabled && (config.alarm2.days_mask & 0x7F))));
    }
    lampCounterOnSecond(isDisplayOutputEnabled(), isAntiPoisonActive() ? 1000 : nixie6GetBrightnessPermille());
    {   // звук: DMA отыграл всё, а данных нет (вставлена тишина), или битое чтение карты — в журнал
        uint32_t und = 0, rdUs = 0, shortRd = 0;
        audioDiagTake(und, rdUs, shortRd);
        diagCount(DIAG_AUDIO_UNDERRUN, und);
        diagCount(DIAG_AUDIO_SHORTREAD, shortRd);
        if (und || shortRd) {
            Console.printf("\n[AUDIO] Опустошений буфера %lu, коротких чтений %lu, чтение карты до %lu мс\n",
                           static_cast<unsigned long>(und), static_cast<unsigned long>(shortRd),
                           static_cast<unsigned long>(rdUs / 1000));
        }
    }

    time_t currentTime = tickUtc;
    time_t localTime = utcToLocal(currentTime);
    
    struct tm* tm_info = gmtime(&currentTime);
    struct tm local_tm_info;
    gmtime_r(&localTime, &local_tm_info);
    uint8_t currentSecond = tm_info->tm_sec;
    const bool displayActiveByScheduleNow = displayManager.isDisplayActiveBySchedule(local_tm_info);
    const bool overrideWasActive = displayManager.isSleepOverrideActive();
    if (g_motionWake && (displayActiveByScheduleNow || displayManager.isSleepOverrideActive())) {
        g_motionWake = false;   // дальше горят по расписанию или включены вручную
    } else if (g_motionWake && !motionWakeActive()) {
        g_motionWake = false;
        g_motionFade = true;
        Console.printf("\n[PIR] Движения нет %u мин: лампы гаснут\n", config.motion_minutes);
    }
    const bool scheduleOrUserNow = displayManager.isDisplayActiveNow(local_tm_info) || g_motionWake;
    if (scheduleOrUserNow) g_motionFade = false;
    if (g_lampsMinute < 0) {   // первый тик после старта
        // заставки нет: в режиме отпуска и после сбоя/программной перезагрузки (лампы не мигают ночью)
        if (scheduleOrUserNow || config.vacation || diagWarmBoot()) {   // в режиме отпуска показа после включения нет
            g_bootMinuteDone = true;
        } else {
            g_bootHold = true;
            g_bootHoldUntilMs = millis() + kBootShowMs;
            Console.println("\n[DISP] Включение в часы сна: лампы 5 с, затем плавно погаснут");
        }
    }
    if (g_bootHold && static_cast<int32_t>(millis() - g_bootHoldUntilMs) >= 0) {
        g_bootHold = false;
        g_bootMinuteDone = true;
        if (!scheduleOrUserNow && g_lampsOn && g_goodnight == Goodnight::Off) {
            g_goodnight = Goodnight::Fade;   // сразу затухание, антиотравление пропускаем
            g_bootFade = true;
            brightnessDimForSleep(true);
        }
    }
    // Сверка на смене минуты, а также сразу, если ответ расписания поменялся посреди минуты
    // (правка расписания в вебе или командой, смена выходных/часового пояса)
    const bool schedChanged = g_lampsMinute >= 0 && scheduleOrUserNow != g_lampsSchedPrev;
    g_lampsSchedPrev = scheduleOrUserNow;
    if (g_lampsMinute != local_tm_info.tm_min || schedChanged) {
        if (config.vacation) {
            // режим отпуска: лампы погашены displayLampsOn(), уход в сон не нужен
        } else if (g_lampsMinute >= 0 && !g_bootMinuteDone) {
            // идёт показ после включения — смена минуты ничего не делает
        } else if (g_lampsMinute >= 0) {
            if (scheduleOrUserNow) {
                goodnightCancel();
                g_lampsOn = true;
            } else if (g_lampsOn && g_goodnight == Goodnight::Off && g_motionFade) {
                g_motionFade = false;   // горели по движению недолго — сразу затухание
                g_goodnight = Goodnight::Fade;
                brightnessDimForSleep(true);
            } else if (g_lampsOn && g_goodnight == Goodnight::Off) {
                // наступило время сна: сначала антиотравление, затухание — потом
                g_goodnight = Goodnight::AntiPoison;
                const bool apStarted = displayManager.supportsAntiPoison() && displayManager.isTimeViewActive() &&
                                       !alarmWantsLamps() && startCathodesAntiPoisonProcedure();
                if (apStarted) lastAntiPoisonHourMarker = (local_tm_info.tm_yday * 24) + local_tm_info.tm_hour;
                Console.println("\n[DISP] Уход в сон: антиотравление, затем затухание");
            }
        }
        g_lampsMinute = local_tm_info.tm_min;
    }
    if (g_goodnight == Goodnight::AntiPoison && !isAntiPoisonActive()) {
        g_goodnight = Goodnight::Fade;
        brightnessDimForSleep(true);
    } else if (g_goodnight == Goodnight::Fade && brightnessAtTarget()) {
        brightnessDimForSleep(false);
        g_goodnight = Goodnight::Off;
        g_bootFade = false;
        g_lampsOn = false;   // погасит этот же тик ниже
    }
    if (g_previewOn && !previewActive()) g_previewOn = false;
    const bool displayActiveNow = displayLampsOn();   // расписание, пользователь или будильник
    if (overrideWasActive && !displayManager.isSleepOverrideActive() && displayActiveByScheduleNow) {
        Console.println("\n[DISP] Ручная активация сброшена: наступил штатный интервал активности");
    }

    const bool displayShowsTimeNow = displayManager.isTimeViewActive();
    const int32_t hourMarker = (local_tm_info.tm_yday * 24) + local_tm_info.tm_hour;
    const bool shouldRunAntiPoison = displayManager.supportsAntiPoison() &&
                                     displayActiveNow &&
                                     displayShowsTimeNow &&
                                     !alarmWantsLamps() &&   // во время будильника видно время, а не перебор цифр
                                     !g_bootHold && g_goodnight == Goodnight::Off &&   // не в показе после включения и не при уходе в сон
                                     local_tm_info.tm_min == 0 &&
                                     local_tm_info.tm_sec == 1 &&
                                     hourMarker != lastAntiPoisonHourMarker;

    if (!displayShowsTimeNow && isAntiPoisonActive()) {
        stopCathodesAntiPoisonProcedure("антиотравление разрешено только в time view");
    }

    if (shouldRunAntiPoison) {
        if (startCathodesAntiPoisonProcedure()) {
            lastAntiPoisonHourMarker = hourMarker;
        }
    }

    const bool displayShouldBeEnabled = displayActiveNow || isAntiPoisonActive();
    if (!displayStateInitialized) {
        prevDisplayShouldBeEnabled = displayShouldBeEnabled;
        displayStateInitialized = true;
    } else if (prevDisplayShouldBeEnabled != displayShouldBeEnabled) {
        if (displayShouldBeEnabled) {
            Console.println("\n[DISP] Дисплей активен - выход из режима гашения");
        } else {
            Console.println("\n[DISP] Активен режим гашения индикаторов");
        }
        prevDisplayShouldBeEnabled = displayShouldBeEnabled;
    }

    // Сон: сначала пустой кадр, потом OE (одного OE мало — см. Nixie6SpiDriver::setBlanked)
    if (!bootResetPrompting()) {   // ждём подтверждения сброса — лампы мигают, тик их не трогает
        displayManager.setBlanked(!displayShouldBeEnabled);
        if (isDisplayOutputEnabled() != displayShouldBeEnabled) {
            setDisplayOutputEnabled(displayShouldBeEnabled);
        }
    }

    const bool bellEnabled = bellSchedulerIsEnabled();
    const bool bellActive = bellSchedulerIsActiveNow(local_tm_info);
    if (!bellStateInitialized) {
        prevBellEnabled = bellEnabled;
        prevBellActive = bellActive;
        bellStateInitialized = true;
    } else if (prevBellEnabled != bellEnabled || prevBellActive != bellActive) {
        if (!bellEnabled) {
            Console.println("\n[BELL] Бой отключен в настройках");
        } else if (!bellActive) {
            Console.println("\n[BELL] Активен режим тишины - бой временно неактивен");
        } else if (prevBellEnabled && !prevBellActive) {
            Console.println("\n[BELL] Режим боя восстановлен - выход из режима тишины");
        } else {
            Console.println("\n[BELL] Бой включен в настройках и активен по расписанию");
        }
        prevBellEnabled = bellEnabled;
        prevBellActive = bellActive;
    }

    // Универсальное обновление дисплея по политике типа часов
    if (isAntiPoisonActive()) {
        // Пока идет антиотравление, не перетираем цифры штатным обновлением.
    } else if (displayActiveNow && displayManager.shouldUpdateOnSecond(currentSecond)) {
        displayManager.updateFromLocalTime(local_tm_info, millis(),
                                           config.alarm1.hour, config.alarm1.minute,
                                           config.alarm2.hour, config.alarm2.minute);
    }

    // Неблокирующие небезусловные действия — после коммита кадра секунды.
    chimeSchedulerOnTick(local_tm_info);

    const DisplayDebugInfo dispDbg = displayManager.getDebugInfo();
    
    // Индикация работы
    if (printEnabled) {
        if (ds3231_available && !sqwFailed) {
            Console.print("/");
        } else {
            Console.print("*");
        }
        
        if (currentSecond % 20 == 0) {
            if(ds3231_available && sqwFailed) {
                Console.print("\n[WARN] SQW не доступен");    
            }
            printTime();
            if (!displayShouldBeEnabled) {
                Console.print("\n [DISP] Погашен");
            } else if (!dispDbg.available) {
                Console.printf("\n [DISP] backend not implemented for type=%u digits=%u",
                              static_cast<unsigned>(config.clock_type),
                              static_cast<unsigned>(config.clock_digits));
            } else if (dispDbg.reverseFormat) {
                Console.printf("\n [DISP] %02X:%02X:%02X 0x%02X", dispDbg.hh, dispDbg.mm, dispDbg.ss, dispDbg.status);
            } else {
                Console.printf("\n [DISP] 0x%02X %02X:%02X:%02X", dispDbg.status, dispDbg.hh, dispDbg.mm, dispDbg.ss);
            }
        }
    }
    
    checkAlarmsAtTick(currentTime, local_tm_info);

    // Контрольная сверка строго в 00 секунд каждых 5 минут: 00, 05, 10, ...
    // ВАЖНО: делаем после обновления кадра секунды, чтобы SQW->display задержка
    // оставалась максимально стабильной и не зависела от I2C операций.
    // Источник сверки = текущий активный источник времени (DS3231 или System RTC)
    struct tm tickUtcTm;
    gmtime_r(&currentTime, &tickUtcTm);
    if (tickUtcTm.tm_sec == 0 && (tickUtcTm.tm_min % 5) == 0 && currentTime != lastFiveMinuteSyncMarkUtc) {
        const time_t checkedUtc = getCurrentUTCTime();
        lastFiveMinuteSyncMarkUtc = currentTime;

        // Применяем корректировку в базу тика уже ПОСЛЕ коммита текущего кадра,
        // чтобы не менять отображаемую секунду в этом проходе.
        if (checkedUtc > 0) {
            tickUtc = checkedUtc;
        }

        if (printEnabled) {
            if (currentTimeSource == EXTERNAL_DS3231 && ds3231_available) {
                Console.print("\n[DS3231] RTC time read");
            } else {
                Console.print("\n[RTC] RTC time read");
            }
        }
    }
    
    // Синхронизация
    static uint8_t lastSyncHour = 255;
    if (!otaIsBusy() && (local_tm_info.tm_hour == 3 || local_tm_info.tm_hour == 15) && local_tm_info.tm_min == 5) {
        if (local_tm_info.tm_hour != lastSyncHour) {
            netRequestTimeSync();
            lastSyncHour = local_tm_info.tm_hour;
        }
    }

}