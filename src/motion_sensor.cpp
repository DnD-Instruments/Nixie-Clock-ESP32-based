#include "motion_sensor.h"
#include "console_io.h"
#include "hardware.h"
#include "platform_profile.h"
#include "display/nixie_6_spi.h"

namespace {

// Кандидаты: свободные ноги энкодера на макете. Лента (15) не трогаем — она занята подсветкой.
const uint8_t kPins[] = {ENC_BTN, ENC_A, ENC_B};
constexpr uint8_t kN = sizeof(kPins) / sizeof(kPins[0]);
constexpr uint32_t kSampleMs = 20;

bool g_used = false;            // ноги свободны (энкодер выключен профилем)
bool g_test = true;             // проверка включена с запуска (тестовая прошивка)
bool g_level[kN] = {};
uint8_t g_same[kN] = {};
uint32_t g_since[kN] = {};
uint32_t g_count = 0;
int g_pin = -1;
uint32_t g_lastSample = 0;

}  // namespace

void motionInit() {
    g_used = !platformGetCapabilities().encoder_enabled;
    if (!g_used) {
        Console.print("\n[PIR] Энкодер включён: его ноги заняты, проверка датчика движения выключена");
        return;
    }
    for (uint8_t i = 0; i < kN; ++i) {
        pinMode(kPins[i], INPUT_PULLDOWN);   // выход датчика активный высокий; без датчика — низкий
        g_level[i] = false;
        g_since[i] = millis();
    }
    Console.printf("\n[PIR] Проверка датчика движения: ноги %u, %u, %u; подсветка кнопки повторяет выход",
                   kPins[0], kPins[1], kPins[2]);
}

void motionService() {
    if (!g_used) return;
    const uint32_t now = millis();
    if (now - g_lastSample < kSampleMs) return;
    g_lastSample = now;
    for (uint8_t i = 0; i < kN; ++i) {
        const bool v = digitalRead(kPins[i]) == HIGH;
        if (v == g_level[i]) { g_same[i] = 0; continue; }
        if (++g_same[i] < 2) continue;   // две выборки подряд — не помеха
        g_same[i] = 0;
        g_level[i] = v;
        const uint32_t dur = now - g_since[i];
        g_since[i] = now;
        if (v) {
            ++g_count;
            g_pin = kPins[i];
            if (g_test) Console.printf("\n[PIR] Движение (GPIO%u), №%lu; перед этим тихо %lu с", kPins[i],
                                       static_cast<unsigned long>(g_count), static_cast<unsigned long>(dur / 1000));
        } else if (g_test) {
            Console.printf("\n[PIR] Тихо (GPIO%u), движение длилось %lu,%lu с", kPins[i],
                           static_cast<unsigned long>(dur / 1000), static_cast<unsigned long>((dur % 1000) / 100));
        }
    }
    if (g_test) nixie6SetButtonLed(motionNow());
    setDisplayOeHold(g_test);   // ВРЕМЕННО: подсветка кнопки работает и при погашенных лампах
}

bool motionTestActive() { return g_used && g_test; }

bool motionNow() {
    for (uint8_t i = 0; i < kN; ++i) if (g_level[i]) return true;
    return false;
}

int motionPin() { return g_pin; }
uint32_t motionCount() { return g_count; }

bool motionHandleCommand(const String& c) {
    if (c == "pir") {
        if (!g_used) { Console.println("[PIR] Энкодер включён — ноги датчика заняты"); return true; }
        Console.printf("[PIR] Проверка: %s; сейчас: %s; срабатываний: %lu; нога: %s\n", g_test ? "вкл" : "выкл",
                       motionNow() ? "движение" : "тихо", static_cast<unsigned long>(g_count),
                       g_pin < 0 ? "ещё не видели" : String(g_pin).c_str());
        for (uint8_t i = 0; i < kN; ++i) Console.printf("  GPIO%u: %s\n", kPins[i], g_level[i] ? "HIGH" : "low");
        return true;
    }
    if (c == "pir test on" || c == "pir test off") {
        g_test = c.endsWith("on");
        Console.println(g_test ? "[PIR] Проверка включена: подсветка кнопки повторяет датчик"
                               : "[PIR] Проверка выключена: подсветка кнопки — снова по будильникам");
        return true;
    }
    return false;
}
