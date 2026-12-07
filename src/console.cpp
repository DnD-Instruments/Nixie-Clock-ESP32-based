#include <esp_task_wdt.h>
#include "console_io.h"
#include "console.h"
#include "diag.h"

namespace {
constexpr uint32_t kLineTimeoutMs = 2000;  // строка, начатая в терминале, должна закончиться за это время
}

String consoleReadLine() {
    if (!Console.available()) {
        return String();
    }

    String line;
    const uint32_t started = millis();
    while (millis() - started < kLineTimeoutMs) {
        esp_task_wdt_reset();
        if (!Console.available()) {
            delay(1);
            continue;
        }
        const int c = Console.read();
        if (c == '\r' || c == '\n') {
            // "\r\n" / "\n\r" — забираем парный символ, чтобы не получить пустую строку следом
            delay(2);
            if (Console.available()) {
                const int next = Console.peek();
                if ((c == '\r' && next == '\n') || (c == '\n' && next == '\r')) {
                    Console.read();
                }
            }
            break;
        }
        line += static_cast<char>(c);
    }

    // Ответ — всегда с новой строки: PuTTY по Enter возвращает курсор в начало той же строки
    Console.print("\r\n");
    line.trim();
    return line;
}

String consoleWaitLine() {
    while (!Console.available()) {
        esp_task_wdt_reset();   // ждём ввод в терминале сколько угодно — это не зависание
        diagLoopTick();         // и не остановка цикла для диагностики
        delay(20);
    }
    return consoleReadLine();
}
