#include "console_io.h"
#include "rtc_calibration.h"

#include <Arduino.h>
#include <Preferences.h>
#include <Wire.h>
#include <RTClib.h>

extern RTC_DS3231* rtc;
extern bool ds3231_available;

namespace {

constexpr uint8_t kAddr = 0x68;
constexpr uint8_t kRegAging = 0x10;
constexpr uint8_t kRegControl = 0x0E;
constexpr uint8_t kRegStatus = 0x0F;
constexpr float kLsbPpm = 0.1f;        // 1 единица Aging ≈ 0,1 ppm при 25 °C
constexpr float kGain = 0.7f;          // доля поправки за раз (без перерегулирования)
constexpr time_t kMinIntervalS = 86400;   // меньше суток — уход в 2 с слишком грубая оценка

struct CalState {
    uint32_t magic;
    int64_t base;        // с какого момента (UTC) DS3231 идёт без подстройки; 0 — неизвестно
    int64_t lastEval;
    float lastPpm;
};
constexpr uint32_t kMagic = 0x52544343;   // RTCC

CalState g_state = {kMagic, 0, 0, 0.0f};
int8_t g_aging = 0;

bool readReg(uint8_t reg, uint8_t& v) {
    Wire.beginTransmission(kAddr);
    Wire.write(reg);
    if (Wire.endTransmission(false) != 0) return false;
    if (Wire.requestFrom(kAddr, static_cast<uint8_t>(1)) != 1) return false;
    v = Wire.read();
    return true;
}

bool writeReg(uint8_t reg, uint8_t v) {
    Wire.beginTransmission(kAddr);
    Wire.write(reg);
    Wire.write(v);
    return Wire.endTransmission() == 0;
}

void save() {
    Preferences p;
    if (p.begin("rtccal", false, "cfg_nvs") || p.begin("rtccal", false)) {
        p.putBytes("s", &g_state, sizeof(g_state));
        p.end();
    }
}

}  // namespace

void rtcSetupBatteryMode() {
    // writeSqwPinMode() библиотеки не трогает EOSC и BBSQW, а эти биты хранятся, пока жива батарейка.
    // EOSC=0: генератор идёт и от батарейки; BBSQW=0: меандр SQW без питания выключен;
    // A1IE=A2IE=0: будильники DS3231 не используются. INTCN и частоту SQW задаёт writeSqwPinMode().
    uint8_t ctrl = 0;
    if (!readReg(kRegControl, ctrl)) return;
    const uint8_t want = ctrl & static_cast<uint8_t>(~(0x80 | 0x40 | 0x20 | 0x03));
    if ((ctrl & 0xC3) == 0) return;
    const bool ok = writeReg(kRegControl, want);
    Console.printf("\n[RTC] Режим батарейки: регистр 0x0E 0x%02X → 0x%02X%s", ctrl, want, ok ? "" : " [ERR] ошибка записи");
}

void rtcCalInit() {
    Preferences p;
    if (p.begin("rtccal", true, "cfg_nvs") || p.begin("rtccal", true)) {
        CalState s = {};
        if (p.getBytesLength("s") == sizeof(s) && p.getBytes("s", &s, sizeof(s)) == sizeof(s) && s.magic == kMagic) {
            g_state = s;
        }
        p.end();
    }
    uint8_t v = 0;
    if (ds3231_available && readReg(kRegAging, v)) g_aging = static_cast<int8_t>(v);
}

bool rtcCalOnNtp(time_t ntpUtc) {
    if (!ds3231_available || !rtc) return false;
    const DateTime ds = rtc->now();
    if (ds.year() < 2025 || ds.year() > 2100) return true;   // мусор в DS3231 — выставить
    const long long err = static_cast<long long>(ds.unixtime()) - static_cast<long long>(ntpUtc);   // + спешат
    if (err >= -1 && err <= 1) {
        if (g_state.base == 0) {   // базы нет (первый раз или после ручной установки) — начинаем копить
            g_state.base = ntpUtc;
            save();
        }
        return false;   // в пределах шага DS3231: не трогаем, копим уход
    }
    const long long interval = static_cast<long long>(ntpUtc) - g_state.base;
    if (g_state.base != 0 && interval >= kMinIntervalS) {
        const float ppm = static_cast<float>(err) * 1e6f / static_cast<float>(interval);
        int delta = static_cast<int>(lroundf(ppm / kLsbPpm * kGain));
        int aging = g_aging + delta;
        aging = aging > 127 ? 127 : (aging < -128 ? -128 : aging);
        if (aging != g_aging && writeReg(kRegAging, static_cast<uint8_t>(static_cast<int8_t>(aging)))) {
            uint8_t ctrl = 0, st = 0;
            // новая поправка применяется после ближайшего измерения температуры — запускаем его (CONV)
            if (readReg(kRegStatus, st) && !(st & 0x04) && readReg(kRegControl, ctrl)) writeReg(kRegControl, ctrl | 0x20);
            Console.printf("\n[RTC][CAL] Уход DS3231 %+lld с за %.1f сут = %+.2f ppm → Aging %d → %d",
                           err, interval / 86400.0, ppm, g_aging, aging);
            g_aging = static_cast<int8_t>(aging);
        }
        g_state.lastPpm = ppm;
        g_state.lastEval = ntpUtc;
    } else {
        Console.printf("\n[RTC][CAL] DS3231 расходится с NTP на %+lld с (база %s) — выставляю, без подстройки",
                       err, g_state.base ? "моложе суток" : "неизвестна");
    }
    return true;   // выставить DS3231; новая база задаётся в rtcCalNoteDsAdjusted
}

void rtcCalNoteDsAdjusted(time_t utc, bool fromNtp) {
    g_state.base = fromNtp ? utc : 0;
    save();
}

int rtcCalAging() { return g_aging; }
float rtcCalLastPpm() { return g_state.lastPpm; }
time_t rtcCalLastEval() { return static_cast<time_t>(g_state.lastEval); }
time_t rtcCalBase() { return static_cast<time_t>(g_state.base); }

void rtcCalPrintInfo() {
    uint8_t v = 0;
    if (ds3231_available && readReg(kRegAging, v)) g_aging = static_cast<int8_t>(v);
    uint8_t ctrl = 0, st = 0;
    if (ds3231_available && readReg(kRegControl, ctrl) && readReg(kRegStatus, st)) {
        Console.printf("[RTC] Регистры: 0x0E=0x%02X 0x0F=0x%02X. На батарейке: генератор %s, SQW %s, 32 кГц %s\n",
                       ctrl, st, (ctrl & 0x80) ? "СТОИТ" : "идёт", (ctrl & 0x40) ? "АКТИВЕН" : "выключен",
                       (st & 0x08) ? "включён" : "выключен");
    }
    Console.printf("[RTC][CAL] Aging: %d (≈ %+.1f ppm поправки)\n", g_aging, -g_aging * kLsbPpm);
    if (g_state.lastEval) {
        Console.printf("[RTC][CAL] Последняя оценка ухода: %+.2f ppm\n", g_state.lastPpm);
    } else {
        Console.println("[RTC][CAL] Оценок ухода ещё не было");
    }
    if (g_state.base) {
        const time_t b = static_cast<time_t>(g_state.base);
        struct tm t;
        gmtime_r(&b, &t);
        Console.printf("[RTC][CAL] Уход копится с %02d.%02d.%04d (DS3231 не подстраивается, пока расхождение ≤ 1 с)\n",
                       t.tm_mday, t.tm_mon + 1, t.tm_year + 1900);
    }
}
