#include "console_io.h"
#include "light_sensor.h"

#include <Arduino.h>
#include <Wire.h>

// VEML7700 (Vishay): регистры 16-битные, little-endian.
//   0x00 ALS_CONF  — усиление, время интегрирования, бит 0 = выключен
//   0x04 ALS       — отсчёт освещённости
//   0x05 WHITE     — белый канал
//   0x07 ID        — младший байт 0x81
namespace {

constexpr uint8_t kAddr = 0x10;
constexpr uint8_t kRegConf = 0x00;
constexpr uint8_t kRegAls = 0x04;
constexpr uint8_t kRegId = 0x07;
constexpr uint8_t kIdLow = 0x81;
// Автодиапазон, интегрирование 100 мс (ALS_IT = 0b0000), питание включено (бит 0 = 0):
//   «чувствительный» — усиление x2 (ALS_GAIN = 0b01): 0.0336 лк/отсчёт, до ~2 200 лк — для темноты;
//   «грубый»         — усиление x1/4 (ALS_GAIN = 0b11): 0.2688 лк/отсчёт, до ~17 600 лк (и выше с насыщением).
// Разрешения — по app note Vishay «Designing the VEML7700» (2024).
struct Range { uint16_t conf; float luxPerCount; };
constexpr Range kSens = {static_cast<uint16_t>(0b01u << 11), 0.0336f};
constexpr Range kCoarse = {static_cast<uint16_t>(0b11u << 11), 0.2688f};
constexpr uint16_t kSwitchToCoarse = 50000;   // x2 почти полон (~1 680 лк) — переходим на x1/4
constexpr uint16_t kSwitchToSens = 5000;      // x1/4 меньше ~1 340 лк — обратно на x2 (с запасом-гистерезисом)
constexpr uint8_t kMaxErrors = 3;          // столько ошибок подряд — считаем, что датчика нет
constexpr uint32_t kReadPeriodMs = 1000;
constexpr uint32_t kReprobePeriodMs = 60000;

bool g_present = false;
bool g_sensitive = true;      // текущий диапазон: true — x2, false — x1/4
bool g_haveValue = false;
float g_lux = 0.0f;
uint16_t g_raw = 0;
uint8_t g_errors = 0;
uint32_t g_lastReadMs = 0;
uint32_t g_lastProbeMs = 0;

bool readReg(uint8_t reg, uint16_t& value) {
    Wire.beginTransmission(kAddr);
    Wire.write(reg);
    if (Wire.endTransmission(false) != 0) return false;   // повторный старт, без STOP
    if (Wire.requestFrom(kAddr, static_cast<uint8_t>(2)) != 2) return false;
    const uint8_t lo = Wire.read();
    const uint8_t hi = Wire.read();
    value = static_cast<uint16_t>(lo | (hi << 8));
    return true;
}

bool writeReg(uint8_t reg, uint16_t value) {
    Wire.beginTransmission(kAddr);
    Wire.write(reg);
    Wire.write(static_cast<uint8_t>(value & 0xFF));
    Wire.write(static_cast<uint8_t>(value >> 8));
    return Wire.endTransmission() == 0;
}

// Найти и настроить датчик. Шина с таймаутом: сломанный датчик не повесит часы.
bool probe() {
    g_lastProbeMs = millis();
    Wire.setTimeOut(20);
    uint16_t id = 0;
    if (!readReg(kRegId, id) || (id & 0xFF) != kIdLow) return false;
    g_sensitive = true;
    return writeReg(kRegConf, kSens.conf);
}

}  // namespace

void lightSensorInit() {
    g_present = probe();
    g_errors = 0;
    g_haveValue = false;
    Console.printf("\n[LIGHT] VEML7700: %s", g_present ? "найден (0x10)" : "не найден — работаем без датчика");
}

void lightSensorService() {
    const uint32_t now = millis();
    if (!g_present) {
        // датчик могли подключить или он «очнулся» — пробуем найти раз в минуту
        if (now - g_lastProbeMs >= kReprobePeriodMs && probe()) {
            g_present = true;
            g_errors = 0;
            g_lastReadMs = now;   // первое измерение — после интегрирования
            Console.print("\n[LIGHT] VEML7700 найден");
        }
        return;
    }
    if (now - g_lastReadMs < kReadPeriodMs) return;
    g_lastReadMs = now;
    uint16_t raw = 0;
    if (!readReg(kRegAls, raw)) {
        if (++g_errors >= kMaxErrors) {
            g_present = false;
            g_haveValue = false;
            Console.print("\n[LIGHT][WARN] VEML7700 не отвечает — работаем без датчика");
        }
        return;
    }
    g_errors = 0;
    // Переключение диапазона: отсчёт после смены — со следующего интегрирования (через ~1 с)
    if (g_sensitive && raw >= kSwitchToCoarse) {
        g_sensitive = false;
        (void)writeReg(kRegConf, kCoarse.conf);
        return;
    }
    if (!g_sensitive && raw <= kSwitchToSens) {
        g_sensitive = true;
        (void)writeReg(kRegConf, kSens.conf);
        return;
    }
    g_raw = raw;
    g_lux = raw * (g_sensitive ? kSens.luxPerCount : kCoarse.luxPerCount);
    g_haveValue = true;
}

// Первое измерение сразу при старте: лампы включаются уже на яркости по освещённости.
// Интегрирование 100 мс; если пришлось сменить диапазон — ещё одно.
bool lightSensorReadNow() {
    for (uint8_t i = 0; i < 2 && g_present && !g_haveValue; ++i) {
        delay(120);
        g_lastReadMs = millis() - kReadPeriodMs;
        lightSensorService();
    }
    return g_haveValue;
}

bool lightSensorPresent() { return g_present; }

bool lightSensorLux(float& lux) {
    if (!g_present || !g_haveValue) return false;
    lux = g_lux;
    return true;
}

void lightSensorPrintInfo() {
    if (!g_present) {
        Console.println("[LIGHT] VEML7700 не найден (адрес 0x10 на шине I2C 39/40) — работаем без датчика");
        return;
    }
    if (!g_haveValue) {
        Console.println("[LIGHT] VEML7700 найден, первое измерение ещё не готово");
        return;
    }
    Console.printf("[LIGHT] VEML7700: %.2f лк (отсчёт %u, усиление %s)\n", g_lux, static_cast<unsigned>(g_raw),
                   g_sensitive ? "x2" : "x1/4");
}
