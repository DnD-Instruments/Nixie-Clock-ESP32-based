#include "brightness_control.h"

#include <Arduino.h>
#include <math.h>

#include "alarm_handler.h"
#include "config.h"
#include "light_sensor.h"
#include "display/nixie_6_spi.h"
#include "hardware.h"

namespace {

constexpr uint16_t kMinPermille = 250;      // яркость на пороге «темно» (25%)
constexpr uint16_t kMaxPermille = 1000;     // яркость на пороге «светло» (100%)
constexpr uint32_t kTickMs = 20;            // шаг регулятора
constexpr float kLuxTauS = 2.0f;            // сглаживание освещённости (постоянная времени, с)
constexpr float kSlewPermillePerS = 350.0f; // скорость изменения яркости: 25% -> 100% за ~2 с
constexpr float kDeadbandPermille = 15.0f;  // мёртвая зона: мелкие колебания света не трогают яркость

bool g_haveFiltered = false;
float g_logLux = 0.0f;          // сглаженный ln(лк)
float g_target = kMaxPermille;  // куда идём
float g_current = kMaxPermille; // где сейчас (дробная — плавность без ступенек)
uint32_t g_lastTickMs = 0;
bool g_snap = false;
uint16_t g_forced = 0;          // проверка: яркость задана командой disp br (0 — по датчику)
bool g_dimForSleep = false;     // уход в сон: цель — минимум            // следующий шаг — сразу в цель

float targetFor(float logLux) {
    const float lo = logf(static_cast<float>(config.brightness_sensor_min > 0 ? config.brightness_sensor_min : 1));
    const float hi = logf(static_cast<float>(config.brightness_sensor_max > config.brightness_sensor_min
                                                 ? config.brightness_sensor_max
                                                 : config.brightness_sensor_min + 1));
    float t = (logLux - lo) / (hi - lo);
    t = t < 0 ? 0 : (t > 1 ? 1 : t);
    return kMinPermille + t * (kMaxPermille - kMinPermille);
}

}  // namespace

void brightnessService() {
    const uint32_t now = millis();
    if (now - g_lastTickMs < kTickMs) return;
    const float dt = (now - g_lastTickMs) / 1000.0f;
    g_lastTickMs = now;

    float lux = 0;
    const bool active = config.brightness_control_enabled && config.light_sensor_module && lightSensorLux(lux);
    if (!active) {
        g_haveFiltered = false;
        g_target = kMaxPermille;
    } else {
        const float l = logf(lux < 0.05f ? 0.05f : lux);   // ниже 0,05 лк — одна и та же «темнота»
        if (!g_haveFiltered) {
            g_logLux = l;
            g_haveFiltered = true;
        } else {
            g_logLux += (l - g_logLux) * (dt / (kLuxTauS + dt));
        }
        const float want = targetFor(g_logLux);
        // мёртвая зона — но на краях (25% / 100%) доходим точно
        if (fabsf(want - g_target) >= kDeadbandPermille || want <= kMinPermille || want >= kMaxPermille) {
            g_target = want;
        }
    }

    if (g_forced) g_target = g_forced;
    if (g_dimForSleep) g_target = kMinPermille;
    if (alarmIsActive()) g_target = kMaxPermille;   // будильник: полная яркость при любой освещённости

    // Лампы погашены (сон по расписанию) или старт — яркость сразу в цель: при включении лампы
    // загораются на яркости по освещённости, без «разгорания».
    if (g_snap || !isDisplayOutputEnabled()) {
        g_current = g_target;
        g_snap = false;
    }

    const float step = kSlewPermillePerS * dt;
    if (g_current < g_target) g_current = (g_target - g_current > step) ? g_current + step : g_target;
    else if (g_current > g_target) g_current = (g_current - g_target > step) ? g_current - step : g_target;

    nixie6SetBrightnessPermille(static_cast<uint16_t>(g_current + 0.5f));
}

void brightnessDimForSleep(bool on) { g_dimForSleep = on; }
void brightnessForceTest(uint16_t permille) { g_forced = permille; }
bool brightnessAtTarget() { return fabsf(g_current - g_target) < 1.0f; }

void brightnessSnap() {
    g_snap = true;
    g_lastTickMs = millis() - kTickMs;
    brightnessService();
}

uint16_t brightnessCurrentPermille() {
    return nixie6GetBrightnessPermille();
}
