#include "ota_manager.h"
#include "console_io.h"
#include "boot_reset.h"

#include <Arduino.h>
#include <esp_task_wdt.h>

#include "audio_task.h"
#include "config.h"
#include "display/display_manager.h"
#include "hardware.h"

extern DisplayManager displayManager;
bool displayLampsOn();

namespace {

constexpr uint8_t kPin = 0;
constexpr uint32_t kHoldMs = 10000;
constexpr uint32_t kConfirmMs = 5000;
constexpr uint32_t kDebounceMs = 40;
constexpr uint32_t kShortMaxMs = 1500;   // дольше — не короткое нажатие: отмена

enum class State : uint8_t { WaitRelease, Idle, Held, PromptRelease, Prompt, ConfirmHeld };
State g_state = State::WaitRelease;      // зажата с самого старта — ждём, пока отпустят
bool g_down = false;
bool g_raw = false;
uint32_t g_rawAt = 0;
uint32_t g_since = 0;

void restoreLamps() {
    const bool on = displayLampsOn();
    displayManager.setBlanked(!on);
    setDisplayOutputEnabled(on);
}

void cancel(const char* why) {
    Console.printf("\n[BOOT] Сброс сети отменён: %s\n", why);
    g_state = State::WaitRelease;
    restoreLamps();
}

void doReset() {
    Console.println("\n[BOOT] Сброс: сети Wi-Fi и пароль доступа стёрты, перезагрузка");
    memset(config.wifi_ssid, 0, sizeof(config.wifi_ssid));
    memset(config.wifi_pass, 0, sizeof(config.wifi_pass));
    memset(config.wifi_ssid_2, 0, sizeof(config.wifi_ssid_2));
    memset(config.wifi_pass_2, 0, sizeof(config.wifi_pass_2));
    setAccessPassword("");   // внутри — сохранение настроек
    configFlush();
    Console.flush();
    delay(500);
    otaConfirmIfPending();   // плановая перезагрузка: эта прошивка рабочая
    ESP.restart();
}

}  // namespace

void bootResetInit() {
    pinMode(kPin, INPUT_PULLUP);
    g_rawAt = millis();
    g_down = g_raw = digitalRead(kPin) == LOW;
}

bool bootResetPrompting() {
    return g_state == State::PromptRelease || g_state == State::Prompt || g_state == State::ConfirmHeld;
}

void bootResetService() {
    const uint32_t now = millis();
    const bool raw = digitalRead(kPin) == LOW;
    if (raw != g_raw) {
        g_raw = raw;
        g_rawAt = now;
    } else if (raw != g_down && now - g_rawAt >= kDebounceMs) {
        g_down = raw;
    }

    switch (g_state) {
        case State::WaitRelease:
            if (!g_down) g_state = State::Idle;
            return;
        case State::Idle:
            if (g_down) { g_state = State::Held; g_since = now; }
            return;
        case State::Held:
            if (!g_down) { g_state = State::Idle; return; }
            if (now - g_since >= kHoldMs) {
                g_state = State::PromptRelease;
                g_since = now;
                Console.println("\n[BOOT] Сброс сети и пароля: отпустите BOOT и коротко нажмите ещё раз (5 с)");
                (void)audioPlaySfx(AudioSfxId::OperationOk);
            }
            break;
        case State::PromptRelease:
            if (!g_down) { g_state = State::Prompt; g_since = now; }
            else if (now - g_since >= kConfirmMs) { cancel("кнопка не отпущена"); return; }
            break;
        case State::Prompt:
            if (g_down) { g_state = State::ConfirmHeld; g_since = now; }
            else if (now - g_since >= kConfirmMs) { cancel("нет подтверждения"); return; }
            break;
        case State::ConfirmHeld:
            if (!g_down) { doReset(); return; }
            if (now - g_since > kShortMaxMs) { cancel("нажатие слишком долгое"); return; }
            break;
    }
    if (bootResetPrompting()) {   // мигание: 250 мс горят, 250 мс погашены — даже если лампы спали
        setDisplayOutputEnabled(true);
        displayManager.setBlanked((now / 250) & 1);
    }
}
