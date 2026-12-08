#include "console_io.h"
#include "event_log.h"

ConsoleIO Console;

// USB CDC ядра Arduino ждёт места в буфере без ограничения, пока порт открыт: терминал, который
// держит порт и не читает, подвешивал бы любую задачу, пишущую в консоль (сторож через 30 с).
// Пишем только то, что влезает; места нет дольше 20 мс — остаток отбрасываем (журнал в RAM полный).
static size_t writeUsb(const uint8_t* buf, size_t size) {
    if (!Serial) return size;   // терминал не подключён — писать некуда
    size_t done = 0;
    uint32_t waitFrom = 0;
    bool waiting = false;
    while (done < size) {
        const int room = Serial.availableForWrite();
        if (room <= 0) {
            if (!waiting) { waiting = true; waitFrom = millis(); }
            if (millis() - waitFrom >= 20) break;
            delay(1);
            continue;
        }
        waiting = false;
        const size_t chunk = (size - done) < static_cast<size_t>(room) ? (size - done) : static_cast<size_t>(room);
        const size_t w = Serial.write(buf + done, chunk);
        if (w == 0) break;
        done += w;
    }
    return size;
}

size_t ConsoleIO::write(uint8_t c) {
    eventLogFeed(&c, 1);
    if (capturing_ && captureOwner_ == xTaskGetCurrentTaskHandle() && capture_.length() < captureMax_) {
        capture_ += static_cast<char>(c);
    }
    return writeUsb(&c, 1);
}

size_t ConsoleIO::write(const uint8_t* buffer, size_t size) {
    eventLogFeed(buffer, size);
    if (capturing_ && captureOwner_ == xTaskGetCurrentTaskHandle()) {
        for (size_t i = 0; i < size && capture_.length() < captureMax_; ++i) {
            capture_ += static_cast<char>(buffer[i]);
        }
    }
    return writeUsb(buffer, size);
}

void ConsoleIO::startCapture(size_t maxBytes) {
    capture_ = "";
    capture_.reserve(512);
    captureMax_ = maxBytes;
    captureOwner_ = xTaskGetCurrentTaskHandle();
    capturing_ = true;
}

String ConsoleIO::stopCapture() {
    capturing_ = false;
    captureOwner_ = nullptr;
    // Обрезка по лимиту могла разрезать UTF-8 символ: убираем незаконченный хвост (иначе JSON битый)
    int end = capture_.length();
    int k = end - 1;
    while (k >= 0 && (static_cast<uint8_t>(capture_[k]) & 0xC0) == 0x80) --k;   // байты продолжения
    if (k >= 0) {
        const uint8_t lead = static_cast<uint8_t>(capture_[k]);
        const int need = lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3 : lead >= 0xC0 ? 2 : 1;
        if (end - k < need) capture_.remove(k);
    }
    String out = capture_;
    capture_ = "";
    return out;
}
