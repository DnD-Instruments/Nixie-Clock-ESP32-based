#include "motion_sensor.h"
#include "config.h"
#include "console_io.h"
#include "hardware.h"
#include "platform_profile.h"

namespace {

constexpr uint8_t kPin = ENC_BTN;   // макет 0.1: датчик на ноге кнопки энкодера (17)
constexpr uint32_t kSampleMs = 20;

bool g_used = false;
bool g_level = false;
uint8_t g_same = 0;
uint32_t g_count = 0;
uint32_t g_lastSample = 0;

}  // namespace

bool motionMinutesValid(uint8_t m) {
    switch (m) {
        case 0: case 1: case 3: case 5: case 10: case 15: case 30: case 60: case MOTION_MIN_CYCLE: return true;
        default: return false;
    }
}

void motionInit() {
    g_used = !platformGetCapabilities().encoder_enabled;
    if (!g_used) return;   // нога занята кнопкой энкодера
    pinMode(kPin, INPUT_PULLDOWN);   // выход датчика активный высокий; без датчика — низкий
    Console.printf("\n[PIR] Датчик движения на GPIO%u", kPin);
}

void motionService() {
    if (!g_used) return;
    const uint32_t now = millis();
    if (now - g_lastSample < kSampleMs) return;
    g_lastSample = now;
    const bool v = digitalRead(kPin) == HIGH;
    if (v != g_level) {
        if (++g_same >= 2) {   // две выборки подряд — не помеха
            g_same = 0;
            g_level = v;
            if (v) ++g_count;
        }
    } else {
        g_same = 0;
    }
    if (g_level) displayMotionSeen();   // пока видит движение — включает/продлевает
}

bool motionAvailable() { return g_used; }
bool motionNow() { return g_level; }
uint32_t motionCount() { return g_count; }

static void printTime() {
    const uint8_t m = config.motion_minutes;
    if (m == 0) Console.println("[PIR] Включение ламп по движению: выключено");
    else if (m == MOTION_MIN_CYCLE) Console.println("[PIR] Включение ламп по движению: до следующего интервала активности");
    else Console.printf("[PIR] Включение ламп по движению: на %u мин\n", m);
}

bool motionHandleCommand(const String& c) {
    if (c == "pir") {
        if (!g_used) { Console.println("[PIR] Энкодер включён — нога датчика занята"); return true; }
        printTime();
        Console.printf("[PIR] Сейчас: %s; срабатываний после включения: %lu\n", g_level ? "движение" : "тихо",
                       static_cast<unsigned long>(g_count));
        return true;
    }
    if (c.startsWith("pir time ")) {
        String a = c.substring(9);
        a.trim();
        const long m = a == "cycle" ? MOTION_MIN_CYCLE : a.toInt();
        if ((a != "0" && m == 0) || m < 0 || m > 255 || !motionMinutesValid(static_cast<uint8_t>(m))) {
            Console.println("ERR pir time: 0 (выкл), 1, 3, 5, 10, 15, 30, 60 или cycle");
            return true;
        }
        config.motion_minutes = static_cast<uint8_t>(m);
        saveConfig();
        printTime();
        return true;
    }
    return false;
}
