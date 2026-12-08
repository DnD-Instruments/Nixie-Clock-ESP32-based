#include "diag.h"
#include "console_io.h"
#include "runtime_counter.h"
#include "time_utils.h"
#include "audio_task.h"
#include "fw_signature.h"
#include "ota_manager.h"

#include <esp_heap_caps.h>
#include <esp_system.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

namespace {

portMUX_TYPE g_mux = portMUX_INITIALIZER_UNLOCKED;
uint32_t g_counters[DIAG_COUNT] = {};

// ---------- загрузка: счётчик аварийных сбросов подряд переживает сброс (RTC-память)
struct BootGuard {
    uint32_t magic;
    uint32_t crashStreak;
};
constexpr uint32_t kGuardMagic = 0x4E58424Fu;   // "NXBO"
constexpr uint32_t kDegradeAfter = 3;
constexpr uint32_t kStableMs = 10UL * 60UL * 1000UL;
RTC_NOINIT_ATTR BootGuard g_guard;
bool g_warm = false, g_crash = false, g_degraded = false;
esp_reset_reason_t g_resetReason = ESP_RST_UNKNOWN;

// ---------- пульс задач
volatile uint32_t g_beat[BEAT_COUNT] = {};
uint32_t g_lastBeatSeen[BEAT_COUNT] = {};
uint32_t g_lastBeatMoveMs[BEAT_COUNT] = {};
bool g_beatWarned[BEAT_COUNT] = {};
const char* const kBeatNames[BEAT_COUNT] = {"звука", "вывода на лампы"};
constexpr uint32_t kBeatStallMs = 5000;
uint32_t g_syncSinceMs = 0;
bool g_syncSeen = false;
bool g_syncWarned = false;
constexpr uint32_t kSyncStallMs = 150000;
uint32_t g_lastWatchMs = 0;

const char* const kNames[DIAG_COUNT] = {
    "SQW от DS3231 пропадал (переход на millis)",
    "Шина I2C зажата и освобождена",
    "microSD: сбой / перемонтирование",
    "Звук: DMA без данных (опустошения)",
    "Звук: короткие чтения с карты",
    "Wi-Fi: связь потеряна",
    "Wi-Fi: попытка подключения не удалась",
    "Синхронизация времени не удалась",
    "Флеш: запись настроек не удалась",
    "Основной цикл стоял дольше 1 с",
    "Задача не отвечала (звук, лампы, синхронизация)",
};

// Блокировки цикла: с 1 с считаем, с 5 с — в журнал ошибок. Секунды при этом не теряются
// (догоняются тиками до 8 с), но кнопка и веб в это время не отвечают.
constexpr uint32_t kStallCountMs = 1000;
constexpr uint32_t kStallWarnMs = 5000;
uint32_t g_lastLoopMs = 0;
uint32_t g_maxStallMs = 0;
uint32_t g_maxStallUptime = 0;

// Пороги ресурсов. Ниже — предупреждение в журнал (один раз на состояние, а не каждую минуту).
constexpr uint32_t kHeapWarn = 30 * 1024;       // свободная куча
constexpr uint32_t kBlockWarn = 16 * 1024;      // самый крупный свободный блок (фрагментация)
constexpr uint32_t kStackWarn = 512;            // запас стека задачи, байт

struct TaskInfo { const char* name; uint32_t size; };
const TaskInfo kTasks[] = {
    {"loopTask", 8192}, {"disp_refresh", 4096}, {"audio_task", 6144},
    {"wifi_sync", 16384}, {"wifi_scan", 8192},
};
constexpr size_t kTaskCount = sizeof(kTasks) / sizeof(kTasks[0]);
uint32_t g_minStack[kTaskCount];   // наименьший замеченный запас (0 — задачу не видели)
bool g_stackWarned[kTaskCount] = {};
bool g_heapWarned = false;
bool g_blockWarned = false;
uint32_t g_lastServiceMs = 0;

void checkTasks() {
    for (size_t i = 0; i < kTaskCount; ++i) {
        TaskHandle_t h = xTaskGetHandle(kTasks[i].name);
        if (!h) continue;
        const uint32_t free = uxTaskGetStackHighWaterMark(h);   // ESP-IDF: в байтах
        if (g_minStack[i] == 0 || free < g_minStack[i]) g_minStack[i] = free;
        if (free < kStackWarn && !g_stackWarned[i]) {
            g_stackWarned[i] = true;
            Console.printf("\n[DIAG][WARN] Стек задачи %s почти исчерпан: свободно %lu из %lu байт",
                           kTasks[i].name, static_cast<unsigned long>(free), static_cast<unsigned long>(kTasks[i].size));
        }
    }
}

// Задачи, которые должны крутиться всегда: замерла — в журнал (один раз, пока не оживёт).
// Убить и перезапустить их на ходу нельзя безопасно (они держат шину SD/SPI и драйверы),
// поэтому только запись: по ней видно, какая задача и когда, а сторож или пользователь перезапустит.
void watchTasks(uint32_t now) {
    for (uint8_t i = 0; i < BEAT_COUNT; ++i) {
        const uint32_t b = g_beat[i];
        if (b == 0) continue;   // задача не запускалась (например, звук выключен)
        if (b != g_lastBeatSeen[i]) {
            g_lastBeatSeen[i] = b;
            g_lastBeatMoveMs[i] = now;
            if (g_beatWarned[i]) {
                g_beatWarned[i] = false;
                Console.printf("\n[DIAG] Задача %s снова работает", kBeatNames[i]);
            }
        } else if (!g_beatWarned[i] && now - g_lastBeatMoveMs[i] >= kBeatStallMs) {
            g_beatWarned[i] = true;
            diagCount(DIAG_TASK_STALL);
            Console.printf("\n[DIAG][ERR] Задача %s не отвечает %lu с", kBeatNames[i],
                           static_cast<unsigned long>((now - g_lastBeatMoveMs[i]) / 1000));
        }
    }
    if (isSyncInProgress()) {
        if (!g_syncSeen) { g_syncSeen = true; g_syncSinceMs = now; }
        if (!g_syncWarned && now - g_syncSinceMs >= kSyncStallMs) {
            g_syncWarned = true;
            diagCount(DIAG_TASK_STALL);
            Console.print("\n[SYNC][ERR] Синхронизация времени не завершилась за 2,5 мин (задача зависла)");
        }
    } else {
        g_syncSeen = false;
        g_syncWarned = false;
    }
}

}  // namespace

void diagBootInit() {
    g_resetReason = esp_reset_reason();
    const esp_reset_reason_t r = g_resetReason;
    g_crash = r == ESP_RST_PANIC || r == ESP_RST_INT_WDT || r == ESP_RST_TASK_WDT || r == ESP_RST_WDT;
    g_warm = g_crash || r == ESP_RST_SW;
    if (g_guard.magic != kGuardMagic || !g_warm) {   // включение питания: RTC-память — мусор
        g_guard.magic = kGuardMagic;
        g_guard.crashStreak = 0;
    }
    if (g_crash) {
        ++g_guard.crashStreak;
    } else {
        g_guard.crashStreak = 0;   // программная перезагрузка (пользователь, обновление) — цепочка прервана
    }
    g_degraded = g_guard.crashStreak >= kDegradeAfter;
}

bool diagWarmBoot() { return g_warm; }
bool diagCrashBoot() { return g_crash; }
bool diagDegraded() { return g_degraded; }

void diagBeat(DiagBeat b) {
    if (b < BEAT_COUNT) g_beat[b] = g_beat[b] + 1;
}

void diagCount(DiagCounter c, uint32_t n) {
    if (c >= DIAG_COUNT || n == 0) return;
    portENTER_CRITICAL(&g_mux);
    g_counters[c] += n;
    portEXIT_CRITICAL(&g_mux);
}

void diagLoopTick() {
    const uint32_t now = millis();
    if (g_lastLoopMs != 0) {
        const uint32_t gap = now - g_lastLoopMs;
        if (gap >= kStallCountMs) {
            diagCount(DIAG_LOOP_STALL);
            if (gap > g_maxStallMs) {
                g_maxStallMs = gap;
                g_maxStallUptime = now / 1000;
            }
            if (gap >= kStallWarnMs) {
                Console.printf("\n[DIAG][WARN] Основной цикл стоял %lu мс (кнопка и веб не отвечали)",
                               static_cast<unsigned long>(gap));
            }
        }
    }
    g_lastLoopMs = now;
}

void diagService() {
    const uint32_t now = millis();
    if (now - g_lastWatchMs >= 1000) {
        g_lastWatchMs = now;
        watchTasks(now);
    }
    if (g_guard.crashStreak > 0 && now >= kStableMs) {
        Console.printf("\n[DIAG] 10 мин без сбоев: счётчик аварийных сбросов подряд (%lu) обнулён%s",
                       static_cast<unsigned long>(g_guard.crashStreak),
                       g_degraded ? "; полный режим — после перезагрузки" : "");
        g_guard.crashStreak = 0;
    }
    if (g_lastServiceMs != 0 && now - g_lastServiceMs < 60000) return;
    g_lastServiceMs = now;

    const uint32_t freeHeap = heap_caps_get_free_size(MALLOC_CAP_8BIT);
    const uint32_t block = heap_caps_get_largest_free_block(MALLOC_CAP_8BIT);
    if (freeHeap < kHeapWarn && !g_heapWarned) {
        g_heapWarned = true;
        Console.printf("\n[DIAG][WARN] Мало свободной памяти: %lu байт", static_cast<unsigned long>(freeHeap));
    } else if (freeHeap >= kHeapWarn * 2) {
        g_heapWarned = false;
    }
    if (block < kBlockWarn && !g_blockWarned) {
        g_blockWarned = true;
        Console.printf("\n[DIAG][WARN] Память раздроблена: крупнейший свободный блок %lu байт",
                       static_cast<unsigned long>(block));
    } else if (block >= kBlockWarn * 2) {
        g_blockWarned = false;
    }
    checkTasks();
}

void diagPrint() {
    checkTasks();
    uint32_t c[DIAG_COUNT];
    portENTER_CRITICAL(&g_mux);
    memcpy(c, g_counters, sizeof(c));
    portEXIT_CRITICAL(&g_mux);

    const uint32_t up = millis() / 1000;
    Console.printf("=== ДИАГНОСТИКА: загрузка %lu, работает %lu д %02lu:%02lu:%02lu ===\n",
                   static_cast<unsigned long>(runtimeCounterGetBootCount()),
                   static_cast<unsigned long>(up / 86400), static_cast<unsigned long>((up / 3600) % 24),
                   static_cast<unsigned long>((up / 60) % 60), static_cast<unsigned long>(up % 60));
    if (g_degraded) {
        Console.println("!! ЩАДЯЩИЙ РЕЖИМ: несколько аварийных сбросов подряд — звук и датчики отключены до перезагрузки");
    }
    if (fwSignatureState() == FWSIG_OK) {
        Console.printf("Подпись прошивки: верна (ключ %u)\n", fwSignatureKeyId());
    } else {
        Console.printf("Подпись прошивки: %s\n", fwSignatureText());
    }
    Console.printf("Аварийных сбросов подряд: %lu%s\n", static_cast<unsigned long>(g_guard.crashStreak),
                   g_crash ? " (последний запуск — после сбоя)" : "");
    Console.println("-- Сбои с момента включения --");
    for (uint8_t i = 0; i < DIAG_COUNT; ++i) {
        Console.printf("  %s: %lu\n", kNames[i], static_cast<unsigned long>(c[i]));
    }
    Console.printf("  %s: %lu\n", "DS3231: отброшенные чтения", static_cast<unsigned long>(timeDs3231BadReads()));
    if (g_maxStallMs) {
        Console.printf("  Самая долгая остановка цикла: %lu мс (на %lu с работы)\n",
                       static_cast<unsigned long>(g_maxStallMs), static_cast<unsigned long>(g_maxStallUptime));
    }
    Console.println("-- Память --");
    Console.printf("  Свободно: %lu байт, минимум с включения: %lu, крупнейший блок: %lu\n",
                   static_cast<unsigned long>(heap_caps_get_free_size(MALLOC_CAP_8BIT)),
                   static_cast<unsigned long>(heap_caps_get_minimum_free_size(MALLOC_CAP_8BIT)),
                   static_cast<unsigned long>(heap_caps_get_largest_free_block(MALLOC_CAP_8BIT)));
    Console.println("-- Стеки задач (наименьший запас, байт) --");
    for (size_t i = 0; i < kTaskCount; ++i) {
        if (g_minStack[i] == 0) continue;
        Console.printf("  %s: %lu из %lu\n", kTasks[i].name, static_cast<unsigned long>(g_minStack[i]),
                       static_cast<unsigned long>(kTasks[i].size));
    }
}
