#pragma once

#include <Arduino.h>
#include <time.h>
#include "display/display_manager.h"

// 32-битный кадр: 8 бит флагов + 6 нибблов (24 бита)
struct Nixie6Frame {
    uint8_t startFlags = 0;
    uint8_t nibbles[6] = {0, 0, 0, 0, 0, 0};

    uint32_t pack() const {
        return (static_cast<uint32_t>(startFlags) << 24) |
               (static_cast<uint32_t>(nibbles[0] & 0x0F) << 20) |
               (static_cast<uint32_t>(nibbles[1] & 0x0F) << 16) |
               (static_cast<uint32_t>(nibbles[2] & 0x0F) << 12) |
               (static_cast<uint32_t>(nibbles[3] & 0x0F) << 8) |
               (static_cast<uint32_t>(nibbles[4] & 0x0F) << 4) |
               (static_cast<uint32_t>(nibbles[5] & 0x0F));
    }
};

enum class Nixie6View : uint8_t {
    DefaultTime = 0,
    Date,
    Alarm1,
    Alarm2,
    Pressure,
    Humidity,
    Temperature,
    EditPlaceholder
};

class Nixie6SpiDriver : public DisplayDriver {
public:
    Nixie6SpiDriver(uint8_t latchPin, uint8_t sckPin, uint8_t mosiPin);

    // DisplayDriver
    void begin() override;
    void setBrightness(uint8_t level) override;
    void showTime(uint8_t hours, uint8_t minutes, uint8_t seconds, bool showColon) override;
    void testPattern() override;
    void showUniformDigits(uint8_t digit);
    // Гашение данными: пока включено, на 74HC595 уходит пустой кадр (все цифры и разделители
    // погашены). Одного OE мало: выходы в Z, входы дешифраторов висят и лампы светят мусор.
    void setBlanked(bool blanked);

    // Навигация
    void trigger1(bool allowAlarmViews = true);  // Основная ветка: time -> date -> alarm1 -> alarm2 -> time
    void trigger2();  // Вторая ветка: pressure -> humidity -> temperature -> time
    void tick(uint32_t nowMs);

    // Заглушка для будущего режима редактирования
    void enterEditPlaceholder();
    void exitEditPlaceholder();

    // Данные для отображения
    void setStartFlags(uint8_t flags);
    void setAlarm1(uint8_t hour, uint8_t minute);
    void setAlarm2(uint8_t hour, uint8_t minute);
    void setPressureMmHg(uint16_t pressure);
    void setHumidityPercent(uint8_t humidity);
    void setTemperatureC(int16_t temperature);
    void updateFromLocalTime(const tm& localTm);

    // Конфигурация
    void setMainModeTimeoutMs(uint32_t timeoutMs);

    // Диагностика
    Nixie6View currentView() const;
    Nixie6Frame currentFrame() const;
    uint32_t packedFrame() const;
    uint32_t packedFrameOutput() const;

    // Вывод кадра в 74HC595
    void pushFrame();

    // Неблокирующая анимация перехода времени (старый кадр -> новый кадр)
    void serviceTransition(uint32_t nowMs);
    void cancelTransition();
    bool isTransitionActive() const;
    bool needsFastService() const;   // идёт переход или яркость < 100% — обслуживать ~1 кГц

private:
    enum class MainMode : uint8_t { Time = 0, Date, Alarm1, Alarm2 };
    enum class AuxMode : uint8_t { Pressure = 0, Humidity, Temperature };

    uint8_t latchPin_;
    uint8_t sckPin_;
    uint8_t mosiPin_;
    uint8_t brightness_ = 128;

    bool editPlaceholder_ = false;
    bool blanked_ = false;
    bool secondaryBranchActive_ = false;

    MainMode mainMode_ = MainMode::Time;
    AuxMode auxMode_ = AuxMode::Pressure;

    uint32_t mainModeTimeoutMs_ = 5000;
    uint32_t modeEnteredAtMs_ = 0;

    uint8_t startFlags_ = 0;

    // Источники данных
    tm localTm_{};
    uint8_t al1Hour_ = 0;
    uint8_t al1Minute_ = 0;
    uint8_t al2Hour_ = 0;
    uint8_t al2Minute_ = 0;
    uint16_t pressureMmHg_ = 760;
    uint8_t humidityPercent_ = 50;
    int16_t temperatureC_ = 23;

    static uint8_t tens(uint8_t value);
    static uint8_t ones(uint8_t value);

    Nixie6Frame buildTimeFrame() const;
    Nixie6Frame buildUniformFrame(uint8_t digit) const;
    Nixie6Frame buildDateFrame() const;
    Nixie6Frame buildAlarmFrame(uint8_t hour, uint8_t minute) const;
    Nixie6Frame buildPressureFrame() const;
    Nixie6Frame buildHumidityFrame() const;
    Nixie6Frame buildTemperatureFrame() const;
    Nixie6Frame buildTimeFrameFromTm(const tm& sourceTm) const;
    Nixie6Frame applyOutputMode(const Nixie6Frame& frame) const;
    uint8_t statusFlagsWithSeparators(bool showHmSeparator = true,
                                      bool showMsSeparator = true) const;

    void maybeStartTimeTransition(const tm& previousTm, const tm& newTm, uint32_t nowMs);
    Nixie6Frame frameForOutputNow(uint32_t nowMs) const;

    void writeBit(bool value);
    void shiftOut32(uint32_t value);

    bool softTransitionEnabled_ = true;
    bool transitionActive_ = false;
    uint32_t transitionStartMs_ = 0;
    uint16_t transitionDurationMs_ = 150;
    Nixie6Frame transitionFrom_{};
    Nixie6Frame transitionTo_{};
    // Накопитель доли нового кадра (‰): на каждом выводе прибавляем текущую долю, при
    // переполнении показываем новый кадр. Пропорция точна при любом периоде обслуживания.
    mutable uint16_t ditherAcc_ = 0;
    // Яркость: накопитель доли «горящих» выводов (‰) и последний выведенный кадр (лишний раз не шлём)
    uint16_t pwmAcc_ = 0;
    bool pwmLit_ = true;       // текущий вывод ШИМ горит
    uint16_t pwmExtUs_ = 0;    // продлить горящий кадр на столько мкс перед гашением
    uint32_t lastOut_ = 0xFFFFFFFFu;
    void outputLit(const Nixie6Frame& lit);
    static uint8_t applyHourFormat(Nixie6Frame& f, uint8_t hour24);
    static void blankHourLeadingZero(Nixie6Frame& f, uint8_t hour);
    void outputPwm(const Nixie6Frame& lit, bool on);
    bool pwmStep();
};

// Яркость ламп, ‰ (1000 — полная). Не через OE: при снятом OE входы дешифраторов висят и лампы
// светят мусор. Поэтому яркость — доля выводов «горящего» кадра против пустого (все цифры
// погашены) в задаче обновления ~1 кГц, с накоплением доли (сигма-дельта): 1000 ступеней.
void nixie6SetBrightnessPermille(uint16_t permille);
uint16_t nixie6GetBrightnessPermille();
void nixie6DarkReport(uint32_t& maxUs, uint32_t& longCount);   // замер тёмных пауз на шине (и сброс)
uint32_t nixie6DarkSecondMax();                                 // самая длинная тёмная пауза за секунду (и сброс)

// Глобальные runtime-настройки soft-transition для Nixie6.
void nixie6SetSoftTransitionEnabled(bool enabled);
// Проверка выходов служебного байта (разделители, светодиоды): биты маски добавляются к каждому кадру.
// Не сохраняется; 0 — выключить. Команда disp bits <hex>.
void nixie6SetTestFlags(uint8_t mask);
void nixie6SetPwmBlock(bool block);   // проверка мерцания: горящие такты подряд (true) или вразброс
// Подсветка кнопки (бит служебного байта): горит вместе с лампами, гаснет при гашении
void nixie6SetButtonLed(bool on);
uint8_t nixie6GetTestFlags();
bool nixie6IsSoftTransitionEnabled();
// 0 — без плавной смены (мгновенно); иначе длительность, мс (до NIXIE6_TRANSITION_MAX_MS).
#define NIXIE6_TRANSITION_MAX_MS 600
void nixie6SetTransitionDurationMs(uint16_t durationMs);
uint16_t nixie6GetTransitionDurationMs();
