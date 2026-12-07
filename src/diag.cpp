#include "diag.h"
#include "console_io.h"
#include "runtime_counter.h"
#include "time_utils.h"

#include <esp_heap_caps.h>
#include <esp_system.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

namespace {

portMUX_TYPE g_mux = portMUX_INITIALIZER_UNLOCKED;
uint32_t g_counters[DIAG_COUNT] = {};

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

}  // namespace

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
