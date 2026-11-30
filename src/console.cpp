#include "console.h"

namespace {
constexpr uint32_t kLineTimeoutMs = 2000;  // строка, начатая в терминале, должна закончиться за это время
}

String consoleReadLine() {
    if (!Serial.available()) {
        return String();
    }

    String line;
    const uint32_t started = millis();
    while (millis() - started < kLineTimeoutMs) {
        if (!Serial.available()) {
            delay(1);
            continue;
        }
        const int c = Serial.read();
        if (c == '\r' || c == '\n') {
            // "\r\n" / "\n\r" — забираем парный символ, чтобы не получить пустую строку следом
            delay(2);
            if (Serial.available()) {
                const int next = Serial.peek();
                if ((c == '\r' && next == '\n') || (c == '\n' && next == '\r')) {
                    Serial.read();
                }
            }
            break;
        }
        line += static_cast<char>(c);
    }

    // Ответ — всегда с новой строки: PuTTY по Enter возвращает курсор в начало той же строки
    Serial.print("\r\n");
    line.trim();
    return line;
}

String consoleWaitLine() {
    while (!Serial.available()) {
        delay(20);
    }
    return consoleReadLine();
}
