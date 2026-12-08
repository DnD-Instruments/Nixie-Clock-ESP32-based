#include "console_io.h"
#include "event_log.h"
#include "audio_task.h"
#include "runtime_counter.h"
#include "timezone_manager.h"

#include <Preferences.h>
#include <esp_system.h>
#include <esp_core_dump.h>
#include <freertos/FreeRTOS.h>
#include <time.h>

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
// Запись: "seq|загрузка|UTC|секунд от старта|повторов|текст". UTC = 0 — время ещё не известно.
// Одинаковые ошибки (с точностью до чисел) не занимают новые ячейки: растёт счётчик повторов,
// время — последнего случая. Пишем во флеш пачкой и не во время звука: запись NVS на сотню
// миллисекунд останавливает оба ядра (звук заикается), а шквал ошибок не изнашивает флеш.
constexpr const char* kNs = "errlog";
constexpr uint8_t kSlots = 30;
constexpr uint8_t kPending = 10;
constexpr size_t kTextLen = 120;
constexpr uint32_t kMinGapMs = 2000;             // не чаще раза в 2 с
constexpr uint32_t kMaxHoldMs = 120000;          // звук играет дольше — пишем всё равно
constexpr time_t kTimeValidFrom = 1735689600;    // 2025-01-01: раньше — часы ещё не знают время

struct Pending {
    char text[kTextLen];
    uint32_t utc;      // последнего случая
    uint32_t upSec;
    uint16_t count;
};
Pending g_pending[kPending];
volatile uint8_t g_pendingCount = 0;
volatile uint32_t g_dropped = 0;       // не влезло в очередь
uint32_t g_firstPendingMs = 0;
uint32_t g_lastWriteMs = 0;

bool openPrefs(Preferences& p, bool ro) {
    // Основной раздел NVS (20 КБ), а не маленький cfg_nvs: там лежат идентичность, настройки и
    // моточасы, их место журнал занимать не должен.
    return p.begin(kNs, ro);
}

uint32_t nowUtc() {
    const time_t t = time(nullptr);
    return t >= kTimeValidFrom ? static_cast<uint32_t>(t) : 0;
}

// Сравнение «та же ошибка»: цифры не учитываем («отличается на 3 с» == «отличается на 5 с»)
bool sameEvent(const char* a, const char* b) {
    while (*a || *b) {
        while (*a >= '0' && *a <= '9') ++a;
        while (*b >= '0' && *b <= '9') ++b;
        if (*a != *b) return false;
        if (!*a) return true;
        ++a; ++b;
    }
    return true;
}

// Добавить в очередь (под g_mux)
void pendingAddLocked(const char* text) {
    // ведущие переводы строк и пробелы — не часть события
    while (*text == '\n' || *text == ' ') ++text;
    if (!*text) return;
    const uint32_t utc = nowUtc(), up = millis() / 1000;
    for (uint8_t i = 0; i < g_pendingCount; ++i) {
        if (sameEvent(g_pending[i].text, text)) {
            if (g_pending[i].count < 65535) ++g_pending[i].count;
            g_pending[i].utc = utc;
            g_pending[i].upSec = up;
            return;
        }
    }
    if (g_pendingCount >= kPending) {
        g_dropped = g_dropped + 1;
        return;
    }
    if (g_pendingCount == 0) g_firstPendingMs = millis();
    Pending& p = g_pending[g_pendingCount];
    strlcpy(p.text, text, sizeof(p.text));
    // обрезка по границе символа UTF-8: не оставляем половину буквы
    {
        size_t n = strlen(p.text);
        size_t start = n;
        while (start > 0 && (static_cast<uint8_t>(p.text[start - 1]) & 0xC0) == 0x80) --start;
        if (start > 0) {
            const uint8_t lead = static_cast<uint8_t>(p.text[start - 1]);
            const size_t need = lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3 : lead >= 0xC0 ? 2 : 1;
            if (n - (start - 1) < need) p.text[start - 1] = '\0';
        }
    }
    p.utc = utc;
    p.upSec = up;
    p.count = 1;
    g_pendingCount = g_pendingCount + 1;
}

void queueError(const char* text) {
    portENTER_CRITICAL(&g_mux);
    pendingAddLocked(text);
    portEXIT_CRITICAL(&g_mux);
}

struct Rec {
    uint32_t seq, boot, utc, up, count;
    String text;
};

// Разбор записи. Старый формат (до 1.12.3): "seq|секунд|текст".
bool parseRec(const String& s, Rec& r) {
    int f[5];
    int n = 0, from = 0;
    while (n < 5) {
        const int bar = s.indexOf('|', from);
        if (bar < 0) break;
        f[n++] = bar;
        from = bar + 1;
    }
    if (n < 2) return false;
    r.seq = s.substring(0, f[0]).toInt();
    if (n == 5) {
        r.boot = s.substring(f[0] + 1, f[1]).toInt();
        r.utc = strtoul(s.substring(f[1] + 1, f[2]).c_str(), nullptr, 10);
        r.up = s.substring(f[2] + 1, f[3]).toInt();
        r.count = s.substring(f[3] + 1, f[4]).toInt();
        r.text = s.substring(f[4] + 1);
    } else {   // старый формат
        r.boot = 0;
        r.utc = 0;
        r.up = s.substring(f[0] + 1, f[1]).toInt();
        r.count = 1;
        r.text = s.substring(f[1] + 1);
    }
    return true;
}

void writeRec(Preferences& p, const char* key, uint32_t seq, uint32_t boot, uint32_t utc, uint32_t up,
              uint32_t count, const char* text) {
    char rec[kTextLen + 64];
    snprintf(rec, sizeof(rec), "%lu|%lu|%lu|%lu|%lu|%s", static_cast<unsigned long>(seq),
             static_cast<unsigned long>(boot), static_cast<unsigned long>(utc), static_cast<unsigned long>(up),
             static_cast<unsigned long>(count), text);
    p.putString(key, rec);
}

void writeOne(Preferences& p, const Pending& e, uint32_t boot) {
    const uint32_t seq = p.getULong("seq", 0) + 1;
    char key[4];
    // та же ошибка уже есть — обновляем её (номер, время, повторы), новую ячейку не занимаем
    for (uint8_t i = 0; i < kSlots; ++i) {
        snprintf(key, sizeof(key), "e%u", static_cast<unsigned>(i));
        if (!p.isKey(key)) continue;
        Rec r;
        if (!parseRec(p.getString(key, ""), r)) continue;
        if (sameEvent(r.text.c_str(), e.text)) {
            writeRec(p, key, seq, boot, e.utc, e.upSec, r.count + e.count, e.text);
            p.putULong("seq", seq);
            return;
        }
    }
    const uint8_t head = p.getUChar("head", 0);
    snprintf(key, sizeof(key), "e%u", static_cast<unsigned>(head));
    writeRec(p, key, seq, boot, e.utc, e.upSec, e.count, e.text);
    p.putUChar("head", static_cast<uint8_t>((head + 1) % kSlots));
    p.putULong("seq", seq);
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
            if (g_lineLen > 0 && isErrorLine(g_line)) pendingAddLocked(g_line);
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
        char text[kTextLen];
        size_t addr = 0, size = 0;
        const bool dump = esp_core_dump_image_get(&addr, &size) == ESP_OK;
        snprintf(text, sizeof(text), "АВАРИЙНАЯ ПЕРЕЗАГРУЗКА: %s%s", resetName(r), dump ? " (coredump сохранён)" : "");
        queueError(text);
        // Где упало: задача, адрес и начало стека вызовов. Адреса превращаются в файл и строку
        // по .elf этой сборки: xtensa-esp32s3-elf-addr2line -pfiaC -e <файл.elf> <адреса>
        if (dump && r != ESP_RST_BROWNOUT) {
            static esp_core_dump_summary_t sum;   // ~200 байт — не на стеке setup()
            if (esp_core_dump_get_summary(&sum) == ESP_OK) {
                char bt[48] = "";
                size_t used = 0;
                const uint32_t depth = sum.exc_bt_info.depth < 4 ? sum.exc_bt_info.depth : 4;
                for (uint32_t i = 0; i < depth && used < sizeof(bt); ++i) {
                    used += snprintf(bt + used, sizeof(bt) - used, " %08lx", static_cast<unsigned long>(sum.exc_bt_info.bt[i]));
                }
                snprintf(text, sizeof(text), "[ERR] Сбой: задача %.15s, PC %08lx, причина %lu, стек%s%s",
                         sum.exc_task, static_cast<unsigned long>(sum.exc_pc),
                         static_cast<unsigned long>(sum.ex_info.exc_cause), bt,
                         sum.exc_bt_info.corrupted ? " (повреждён)" : "");
                queueError(text);
                Console.printf("\n%s", text);
            }
        }
    }
}

void eventLogProcess() {
    if (g_pendingCount == 0 && g_dropped == 0) return;
    const uint32_t now = millis();
    if (now - g_lastWriteMs < kMinGapMs) return;
    if (audioIsPlaying() && now - g_firstPendingMs < kMaxHoldMs) return;   // после звука

    Pending batch[kPending];
    uint8_t n = 0;
    uint32_t dropped = 0;
    portENTER_CRITICAL(&g_mux);
    n = g_pendingCount;
    memcpy(batch, g_pending, sizeof(Pending) * n);
    g_pendingCount = 0;
    dropped = g_dropped;
    g_dropped = 0;
    portEXIT_CRITICAL(&g_mux);
    g_lastWriteMs = now;

    Preferences p;
    if (!openPrefs(p, false)) return;
    const uint32_t boot = runtimeCounterGetBootCount();
    for (uint8_t i = 0; i < n; ++i) writeOne(p, batch[i], boot);
    if (dropped) {
        Pending d = {};
        snprintf(d.text, sizeof(d.text), "[WARN] Журнал: очередь переполнена, не записано событий: %lu",
                 static_cast<unsigned long>(dropped));
        d.utc = nowUtc();
        d.upSec = now / 1000;
        d.count = 1;
        writeOne(p, d, boot);
    }
    p.end();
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
    static Rec recs[kSlots];
    uint8_t n = 0;
    if (openPrefs(p, true)) {
        for (uint8_t i = 0; i < kSlots; ++i) {
            char key[4];
            snprintf(key, sizeof(key), "e%u", static_cast<unsigned>(i));
            if (!p.isKey(key)) continue;
            if (parseRec(p.getString(key, ""), recs[n])) ++n;
        }
        p.end();
    }
    // по порядку записи
    for (uint8_t i = 1; i < n; ++i)
        for (uint8_t j = i; j > 0 && recs[j - 1].seq > recs[j].seq; --j) { Rec t = recs[j]; recs[j] = recs[j - 1]; recs[j - 1] = t; }
    g_muted = true;
    Console.printf("=== ОШИБКИ (последние %u из %u; № | когда (последний раз) | загрузка | повторов | событие) ===\n",
                   static_cast<unsigned>(n), static_cast<unsigned>(kSlots));
    for (uint8_t i = 0; i < n; ++i) {
        const Rec& r = recs[i];
        char when[40];
        if (r.utc) {
            const time_t local = utcToLocal(static_cast<time_t>(r.utc));
            tm t;
            gmtime_r(&local, &t);
            snprintf(when, sizeof(when), "%02d.%02d.%04d %02d:%02d:%02d", t.tm_mday, t.tm_mon + 1, t.tm_year + 1900,
                     t.tm_hour, t.tm_min, t.tm_sec);
        } else {
            snprintf(when, sizeof(when), "%lu с после старта", static_cast<unsigned long>(r.up));
        }
        char boot[16] = "—";
        if (r.boot) snprintf(boot, sizeof(boot), "%lu", static_cast<unsigned long>(r.boot));
        Console.printf("#%lu | %s | %s | ×%lu | %s\n", static_cast<unsigned long>(r.seq), when, boot,
                       static_cast<unsigned long>(r.count), r.text.c_str());
    }
    if (n == 0) Console.println("ошибок нет");
    uint8_t waiting = g_pendingCount;
    if (waiting) Console.printf("(ещё %u ждут записи во флеш — после звука)\n", static_cast<unsigned>(waiting));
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
