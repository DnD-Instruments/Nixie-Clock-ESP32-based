#pragma once

// Консоль прошивки — «тройник» над UART (USB CDC).
// Весь вывод терминала идёт через Console, а не напрямую в Serial: так тот же самый вывод
// команды можно перехватить и вернуть в веб-интерфейс (POST /api/cmd), сохраняя полную
// связность «веб = команды терминала» (docs/WEB_UI.md).

#include <Arduino.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

class ConsoleIO : public Stream {
public:
    void begin(unsigned long baud) { Serial.begin(baud); }

    size_t write(uint8_t c) override;
    size_t write(const uint8_t* buffer, size_t size) override;
    int available() override { return Serial.available(); }
    int read() override { return Serial.read(); }
    int peek() override { return Serial.peek(); }
    void flush() override { Serial.flush(); }
    operator bool() const { return static_cast<bool>(Serial); }

    // Перехват вывода (для веба): всё, что печатает ЭТА ЖЕ задача между start и stop, копируется в буфер.
    // Вывод других задач (звук, синхронизация) в перехват не попадает: String не потокобезопасна,
    // одновременное дописывание из двух задач портило кучу.
    void startCapture(size_t maxBytes = 8192);
    bool isCapturing() const { return capturing_; }
    String stopCapture();

private:
    volatile bool capturing_ = false;
    volatile TaskHandle_t captureOwner_ = nullptr;
    size_t captureMax_ = 0;
    String capture_;
};

extern ConsoleIO Console;
