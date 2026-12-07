#include "console_io.h"
#include "event_log.h"

ConsoleIO Console;

size_t ConsoleIO::write(uint8_t c) {
    eventLogFeed(&c, 1);
    if (capturing_ && captureOwner_ == xTaskGetCurrentTaskHandle() && capture_.length() < captureMax_) {
        capture_ += static_cast<char>(c);
    }
    return Serial.write(c);
}

size_t ConsoleIO::write(const uint8_t* buffer, size_t size) {
    eventLogFeed(buffer, size);
    if (capturing_ && captureOwner_ == xTaskGetCurrentTaskHandle()) {
        for (size_t i = 0; i < size && capture_.length() < captureMax_; ++i) {
            capture_ += static_cast<char>(buffer[i]);
        }
    }
    return Serial.write(buffer, size);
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
