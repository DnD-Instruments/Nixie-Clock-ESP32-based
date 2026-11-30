#include "console_io.h"
#include "event_log.h"

ConsoleIO Console;

size_t ConsoleIO::write(uint8_t c) {
    eventLogFeed(&c, 1);
    if (capturing_ && capture_.length() < captureMax_) {
        capture_ += static_cast<char>(c);
    }
    return Serial.write(c);
}

size_t ConsoleIO::write(const uint8_t* buffer, size_t size) {
    eventLogFeed(buffer, size);
    if (capturing_) {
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
    capturing_ = true;
}

String ConsoleIO::stopCapture() {
    capturing_ = false;
    String out = capture_;
    capture_ = "";
    return out;
}
