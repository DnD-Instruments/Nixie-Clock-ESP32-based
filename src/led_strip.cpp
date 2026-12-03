#include "console_io.h"
#include "led_strip.h"

#include <Arduino.h>

#include "config.h"
#include "display/nixie_6_spi.h"
#include "hardware.h"
#include "command_handler.h"
#include "platform_profile.h"

bool isDisplayOutputEnabled();

namespace {

constexpr uint32_t kFrameMs = 25;          // шаг: градиент и плавное изменение яркости
constexpr uint32_t kKeepAliveMs = 1000;    // повтор неизменного кадра (помеха на линии, замена ленты)
constexpr uint32_t kGradientTurnMs = 60000;   // полный круг оттенков
constexpr uint32_t kSaveDelayMs = 2000;    // ползунок шлёт команды часто — во флеш пишем после паузы
constexpr size_t kBitsPerLed = 24;

rmt_obj_t* g_rmt = nullptr;
bool g_initFailed = false;
rmt_data_t g_items[LED_STRIP_MAX * kBitsPerLed];
uint8_t g_sent[LED_STRIP_MAX * 3];         // последний кадр, порядок GRB
uint8_t g_sentCount = 0;                   // сколько светодиодов сейчас под управлением
uint32_t g_frameAt = 0;
uint32_t g_sentAt = 0;
uint32_t g_saveAt = 0;

bool pinFree() {
#if LED_STRIP_PIN == ENC_BTN
    return !platformGetCapabilities().encoder_enabled;   // нога общая с кнопкой энкодера
#else
    return true;
#endif
}

bool ensureDriver() {
    if (g_rmt) return true;
    if (g_initFailed) return false;
    // 4 блока памяти RMT: больше запас времени до подкачки, меньше шанс порвать кадр
    g_rmt = rmtInit(LED_STRIP_PIN, RMT_TX_MODE, RMT_MEM_192);
    if (!g_rmt) {
        g_initFailed = true;
        Console.println("\n[LED][ERR] RMT не инициализирован, подсветка недоступна");
        return false;
    }
    rmtSetTick(g_rmt, 100);   // 100 нс
    return true;
}

void send(const uint8_t* grb, uint8_t count, bool wait) {
    size_t n = 0;
    for (size_t i = 0; i < static_cast<size_t>(count) * 3; ++i) {
        for (uint8_t mask = 0x80; mask; mask >>= 1) {
            const bool one = grb[i] & mask;
            rmt_data_t& it = g_items[n++];
            it.level0 = 1;
            it.duration0 = one ? 8 : 4;
            it.level1 = 0;
            it.duration1 = one ? 4 : 8;
        }
    }
    if (wait) rmtWriteBlocking(g_rmt, g_items, n);
    else rmtWrite(g_rmt, g_items, n);
}

void blackout() {
    if (!g_rmt || !g_sentCount) return;
    memset(g_sent, 0, sizeof(g_sent));
    delayMicroseconds(300);   // пауза «конец кадра» после предыдущей передачи
    send(g_sent, g_sentCount, true);
    g_sentAt = millis();
}

// Цветовой круг: h 0..1535 -> насыщенный RGB
void wheel(uint32_t h, uint8_t rgb[3]) {
    h %= 1536;
    const uint8_t up = h & 0xFF, down = 255 - up;
    switch (h >> 8) {
        case 0: rgb[0] = 255; rgb[1] = up; rgb[2] = 0; break;
        case 1: rgb[0] = down; rgb[1] = 255; rgb[2] = 0; break;
        case 2: rgb[0] = 0; rgb[1] = 255; rgb[2] = up; break;
        case 3: rgb[0] = 0; rgb[1] = down; rgb[2] = 255; break;
        case 4: rgb[0] = up; rgb[1] = 0; rgb[2] = 255; break;
        default: rgb[0] = 255; rgb[1] = 0; rgb[2] = down; break;
    }
}

void saveLater() {
    g_saveAt = millis() + kSaveDelayMs;
    if (!g_saveAt) g_saveAt = 1;
}

bool parseNumber(const String& s, long lo, long hi, long& out) {
    if (!s.length() || s.length() > 3) return false;
    for (size_t i = 0; i < s.length(); ++i) {
        if (!isDigit(s[i])) return false;
    }
    out = s.toInt();
    return out >= lo && out <= hi;
}

}  // namespace

uint8_t ledStripCount() {
    // по одному светодиоду на лампу; число ламп задаёт профиль изделия
    return config.clock_digits > LED_STRIP_MAX ? LED_STRIP_MAX : config.clock_digits;
}

void ledStripDefaults() {
    config.led_module = 0;
    config.led_on = 1;
    config.led_gradient = 0;
    config.led_brightness = 40;
    config.led_color[0] = 255;
    config.led_color[1] = 100;
    config.led_color[2] = 20;
    config.led_cfg_rev = 1;
}

uint16_t ledStripEffectivePermille() {
    // Яркость вычисляется: уставка (доля от полной) x текущая яркость ламп. Лампы погашены — лента тоже.
    if (!config.led_module || !config.led_on || !isDisplayOutputEnabled()) return 0;
    return static_cast<uint16_t>(static_cast<uint32_t>(config.led_brightness) * nixie6GetBrightnessPermille() / 100);
}

void ledStripOff() {
    blackout();
}

void ledStripService() {
    const uint32_t now = millis();
    if (g_saveAt && static_cast<int32_t>(now - g_saveAt) >= 0) {
        g_saveAt = 0;
        saveConfig();
    }
    if (now - g_frameAt < kFrameMs) return;
    g_frameAt = now;

    if (!config.led_module || !pinFree()) {
        if (g_sentCount) {   // модуль только что сняли — погасить
            blackout();
            g_sentCount = 0;
        }
        return;
    }
    if (!ensureDriver()) return;
    if (!ledStripCount()) return;
    if (ledStripCount() != g_sentCount) {
        blackout();   // лишние светодиоды прежней длины не должны остаться гореть
        g_sentCount = ledStripCount();
        g_sentAt = now - kKeepAliveMs;
        return;
    }

    const uint32_t level = ledStripEffectivePermille();
    uint8_t frame[LED_STRIP_MAX * 3];
    for (uint8_t i = 0; i < g_sentCount; ++i) {
        uint8_t rgb[3] = {config.led_color[0], config.led_color[1], config.led_color[2]};
        if (config.led_gradient) {
            // по ленте — половина круга оттенков, вся картина медленно плывёт
            wheel(static_cast<uint32_t>(static_cast<uint64_t>(now % kGradientTurnMs) * 1536 / kGradientTurnMs) +
                      768u * i / g_sentCount,
                  rgb);
        }
        frame[i * 3 + 0] = static_cast<uint8_t>((rgb[1] * level + 500) / 1000);
        frame[i * 3 + 1] = static_cast<uint8_t>((rgb[0] * level + 500) / 1000);
        frame[i * 3 + 2] = static_cast<uint8_t>((rgb[2] * level + 500) / 1000);
    }
    const size_t bytes = static_cast<size_t>(g_sentCount) * 3;
    if (memcmp(frame, g_sent, bytes) == 0 && now - g_sentAt < kKeepAliveMs) return;
    memcpy(g_sent, frame, bytes);
    g_sentAt = now;
    send(g_sent, g_sentCount, false);   // кадр меньше 1 мс, шаг 25 мс: прошлый уже ушёл
}

void ledStripPrintInfo() {
    Console.printf("\n[LED] Модуль: %s, GPIO%d, светодиодов: %u\n", config.led_module ? "ЕСТЬ" : "НЕТ", LED_STRIP_PIN,
                   static_cast<unsigned>(ledStripCount()));
    if (config.led_module && !pinFree()) Console.println("[LED] Пин занят кнопкой энкодера — лента не работает");
    Console.printf("[LED] Подсветка: %s, уставка %u%%\n", config.led_on ? "ВКЛ" : "ВЫКЛ",
                   static_cast<unsigned>(config.led_brightness));
    Console.printf("[LED] Цвет авто: %s, выбранный цвет #%02X%02X%02X\n", config.led_gradient ? "ВКЛ" : "ВЫКЛ", config.led_color[0],
                   config.led_color[1], config.led_color[2]);
    Console.printf("[LED] Сейчас: лампы %u%%, лента %u%%\n",
                   static_cast<unsigned>((nixie6GetBrightnessPermille() + 5) / 10),
                   static_cast<unsigned>((ledStripEffectivePermille() + 5) / 10));
}

bool ledStripCommand(const String& lowerCmd) {
    if (!lowerCmd.equals("rgb") && !lowerCmd.startsWith("rgb ")) return false;
    String a = lowerCmd.substring(3);
    a.trim();
    long v = 0;
    if (!a.length()) {
        ledStripPrintInfo();
        return true;
    }
    if (a.equals("on") || a.equals("off")) {
        config.led_on = a.equals("on");
        Console.printf("Подсветка: %s\n", config.led_on ? "ВКЛ" : "ВЫКЛ");
    } else if (a.equals("auto on") || a.equals("auto off")) {
        config.led_gradient = a.equals("auto on");
        Console.printf("Цвет подсветки авто: %s\n", config.led_gradient ? "ВКЛ" : "ВЫКЛ");
    } else if (a.startsWith("br ") && parseNumber(a.substring(3), 0, 100, v)) {
        // 0 — выключено, больше 0 — включено с этой яркостью (в вебе одна шкала вместо переключателя)
        config.led_on = v > 0;
        if (v > 0) config.led_brightness = static_cast<uint8_t>(v);
        if (v > 0) displayPreviewBacklight();
        Console.printf("Яркость подсветки: %ld%% (при лампах на 100%%)\n", v);
    } else if (a.startsWith("color ") && a.length() == 12) {
        for (size_t i = 6; i < 12; ++i) {
            if (!isHexadecimalDigit(a[i])) {
                Console.println("ERR rgb color RRGGBB");
                return true;
            }
        }
        const uint32_t c = strtoul(a.c_str() + 6, nullptr, 16);
        config.led_color[0] = c >> 16;
        config.led_color[1] = (c >> 8) & 0xFF;
        config.led_color[2] = c & 0xFF;
        config.led_gradient = 0;   // выбрали цвет — авто выключается
        displayPreviewBacklight();
        Console.printf("Цвет подсветки: #%06lX\n", static_cast<unsigned long>(c));
    } else {
        Console.println("ERR rgb: on | off | br 0..100 | auto on|off | color RRGGBB");
        return true;
    }
    if (!config.led_module) Console.println("Модуль подсветки выключен: svc rgb 1");
    saveLater();
    return true;
}

bool ledStripServiceCommand(const String& a) {
    if (a == "rgb 1" || a == "rgb 0") {
        if (a.endsWith("1") && !pinFree()) {
            Console.println("ERR пин ленты занят кнопкой энкодера");
            return true;
        }
        config.led_module = a.endsWith("1") ? 1 : 0;
        saveConfig();
        Console.println(config.led_module ? "[HW] Подсветка: ЕСТЬ" : "[HW] Подсветка: НЕТ");
        return true;
    }
    return false;
}
