#include "console_io.h"
#include "event_log.h"

#include <Preferences.h>
#include <esp_system.h>
#include <esp_core_dump.h>
#include <freertos/FreeRTOS.h>

namespace {

// ---------- 1. Оперативный журнал (RAM)
constexpr size_t kRingSize = 16384;
char g_ring[kRingSize];
size_t g_head = 0;          // куда писать
bool g_wrapped = false;
bool g_lineStart = true;
volatile bool g_muted = false;   // во время печати журнала — не писать его самого в журнал
portMUX_TYPE g_mux = portMUX_INITIALIZER_UNLOCKED;

// текущая строка — для поиска ошибок
char g_line[160];
size_t g_lineLen = 0;

inline void ringPut(char c) {
    g_ring[g_head++] = c;
    if (g_head >= kRingSize) { g_head = 0; g_wrapped = true; }
}

// ---------- 2. Ошибки во флеше
constexpr const char* kNs = "errlog";
constexpr uint8_t kSlots = 30;
constexpr uint8_t kPending = 6;
char g_pending[kPending][96];
volatile uint8_t g_pendingCount = 0;
uint32_t g_lastWriteMs = 0;

// Основной раздел NVS (20 КБ), а не маленький cfg_nvs: там лежат идентичность, настройки и
// моточасы, их место журнал занимать не должен.
bool openPrefs(Preferences& p, bool ro) {
    return p.begin(kNs, ro);
}

void queueError(const char* text) {
    portENTER_CRITICAL(&g_mux);
    if (g_pendingCount < kPending) {
        strlcpy(g_pending[g_pendingCount], text, sizeof(g_pending[0]));
        g_pendingCount = g_pendingCount + 1;
    }
    portEXIT_CRITICAL(&g_mux);
}

void writeError(const char* text) {
    Preferences p;
    if (!openPrefs(p, false)) return;
    const uint8_t head = p.getUChar("head", 0);
    const uint32_t seq = p.getULong("seq", 0) + 1;
    char key[4];
    snprintf(key, sizeof(key), "e%u", static_cast<unsigned>(head));
    char rec[112];
    // время работы + текст; seq — для упорядочивания
    snprintf(rec, sizeof(rec), "%lu|%lu|%s", static_cast<unsigned long>(seq),
             static_cast<unsigned long>(millis() / 1000), text);
    p.putString(key, rec);
    p.putUChar("head", static_cast<uint8_t>((head + 1) % kSlots));
    p.putULong("seq", seq);
    p.end();
}

// В журнал ошибок — только сбои устройства. Ответ «ERR …» на команду (неверный аргумент, функция
// выключена, неизвестная команда) — отказ выполнить ввод пользователя, а не ошибка: в журнал не идёт.
// Настоящий сбой при выполнении команды (запись во флеш и т. п.) печатается отдельной строкой «[ERR] …».
bool isErrorLine(const char* s) {
    return strstr(s, "[ERR") || strstr(s, "[WARN") || strstr(s, "ERROR") ||
           strstr(s, "[OTA][REJECT]") || strstr(s, "[OTA][ROLLBACK]") || strstr(s, "НЕ ПОДКЛЮЧИЛОСЬ");
}

const char* resetName(esp_reset_reason_t r) {
    switch (r) {
        case ESP_RST_POWERON: return "включение питания";
        case ESP_RST_EXT: return "внешний сброс";
        case ESP_RST_SW: return "программная перезагрузка";
        case ESP_RST_PANIC: return "сбой программы (исключение)";
        case ESP_RST_INT_WDT: return "сторож прерываний";
        case ESP_RST_TASK_WDT: return "сторож задач";
        case ESP_RST_WDT: return "сторожевой таймер";
        case ESP_RST_DEEPSLEEP: return "выход из сна";
        case ESP_RST_BROWNOUT: return "просадка питания";
        case ESP_RST_SDIO: return "SDIO";
        default: return "неизвестно";
    }
}

}  // namespace

void eventLogFeed(const uint8_t* data, size_t len) {
    if (g_muted) return;
    char stamp[16];
    portENTER_CRITICAL(&g_mux);
    for (size_t i = 0; i < len; ++i) {
        const char c = static_cast<char>(data[i]);
        if (c == '\r') continue;
        if (g_lineStart && c != '\n') {
            const uint32_t s = millis() / 1000;
            snprintf(stamp, sizeof(stamp), "%02lu:%02lu:%02lu ", static_cast<unsigned long>(s / 3600),
                     static_cast<unsigned long>((s / 60) % 60), static_cast<unsigned long>(s % 60));
            for (const char* p = stamp; *p; ++p) ringPut(*p);
            g_lineStart = false;
        }
        ringPut(c);
        if (c == '\n') {
            g_line[g_lineLen] = '\0';
            if (g_lineLen > 0 && isErrorLine(g_line) && g_pendingCount < kPending) {
                strlcpy(g_pending[g_pendingCount], g_line, sizeof(g_pending[0]));
                g_pendingCount = g_pendingCount + 1;
            }
            g_lineLen = 0;
            g_lineStart = true;
        } else if (g_lineLen < sizeof(g_line) - 1) {
            g_line[g_lineLen++] = c;
        }
    }
    portEXIT_CRITICAL(&g_mux);
}

void eventLogInit() {
    const esp_reset_reason_t r = esp_reset_reason();
    if (r == ESP_RST_PANIC || r == ESP_RST_INT_WDT || r == ESP_RST_TASK_WDT || r == ESP_RST_WDT ||
        r == ESP_RST_BROWNOUT) {
        char text[96];
        size_t addr = 0, size = 0;
        const bool dump = esp_core_dump_image_get(&addr, &size) == ESP_OK;
        snprintf(text, sizeof(text), "АВАРИЙНАЯ ПЕРЕЗАГРУЗКА: %s%s", resetName(r), dump ? " (coredump сохранён)" : "");
        queueError(text);
    }
}

void eventLogProcess() {
    if (g_pendingCount == 0) return;
    // не чаще раза в 2 с — пачка одинаковых ошибок не изнашивает флеш
    if (millis() - g_lastWriteMs < 2000) return;
    char text[96];
    portENTER_CRITICAL(&g_mux);
    strlcpy(text, g_pending[0], sizeof(text));
    for (uint8_t i = 1; i < g_pendingCount; ++i) strlcpy(g_pending[i - 1], g_pending[i], sizeof(g_pending[0]));
    g_pendingCount = g_pendingCount - 1;
    portEXIT_CRITICAL(&g_mux);
    g_lastWriteMs = millis();
    writeError(text);
}

void eventLogPrintRecent(size_t maxBytes) {
    // копия под замком, печать — без записи в сам журнал
    static char copy[kRingSize];
    size_t n = 0;
    portENTER_CRITICAL(&g_mux);
    if (g_wrapped) {
        const size_t tail = kRingSize - g_head;
        memcpy(copy, g_ring + g_head, tail);
        memcpy(copy + tail, g_ring, g_head);
        n = kRingSize;
    } else {
        memcpy(copy, g_ring, g_head);
        n = g_head;
    }
    portEXIT_CRITICAL(&g_mux);
    size_t from = n > maxBytes ? n - maxBytes : 0;
    while (from < n && copy[from] != '\n' && from > 0) ++from;   // с начала строки
    g_muted = true;
    Console.printf("=== ЖУРНАЛ (время работы ЧЧ:ММ:СС), %u байт ===\n", static_cast<unsigned>(n - from));
    Console.write(reinterpret_cast<const uint8_t*>(copy + from), n - from);
    Console.println("\n=== конец журнала ===");
    g_muted = false;
}

void eventLogPrintErrors() {
    Preferences p;
    if (!openPrefs(p, true)) {
        Console.println("Журнал ошибок пуст");
        return;
    }
    struct Rec { uint32_t seq; String text; };
    Rec recs[kSlots];
    uint8_t n = 0;
    for (uint8_t i = 0; i < kSlots; ++i) {
        char key[4];
        snprintf(key, sizeof(key), "e%u", static_cast<unsigned>(i));
        if (!p.isKey(key)) continue;
        String s = p.getString(key, "");
        const int bar = s.indexOf('|');
        if (bar < 0) continue;
        recs[n].seq = s.substring(0, bar).toInt();
        recs[n].text = s.substring(bar + 1);
        ++n;
    }
    p.end();
    // по порядку записи
    for (uint8_t i = 1; i < n; ++i)
        for (uint8_t j = i; j > 0 && recs[j - 1].seq > recs[j].seq; --j) { Rec t = recs[j]; recs[j] = recs[j - 1]; recs[j - 1] = t; }
    g_muted = true;
    Console.printf("=== ОШИБКИ (последние %u из %u; № | секунд после старта | событие) ===\n",
                   static_cast<unsigned>(n), static_cast<unsigned>(kSlots));
    for (uint8_t i = 0; i < n; ++i) {
        const int bar = recs[i].text.indexOf('|');
        Console.printf("#%lu | %s s | %s\n", static_cast<unsigned long>(recs[i].seq),
                       recs[i].text.substring(0, bar).c_str(), recs[i].text.substring(bar + 1).c_str());
    }
    if (n == 0) Console.println("ошибок нет");
    g_muted = false;
}

void eventLogClearErrors() {
    Preferences p;
    if (openPrefs(p, false)) {
        p.clear();
        p.end();
    }
    Console.println("Журнал ошибок очищен");
}
