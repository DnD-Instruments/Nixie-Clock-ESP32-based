#pragma once

#include <stdint.h>

// Датчик освещённости VEML7700 на общей шине I2C (адрес 0x10, рядом с DS3231).
// Ищется при старте; если его нет, не отвечает или сломан — часы работают как без датчика.
// Все обращения к I2C — только из loop() (там же DS3231), веб берёт сохранённое значение.

void lightSensorInit();              // поиск при старте (после Wire.begin)
void lightSensorService();
bool lightSensorReadNow();           // при старте: дождаться первого измерения (до ~0,3 с)           // из loop(): чтение раз в секунду, повторный поиск раз в минуту
bool lightSensorPresent();           // датчик найден и отвечает
bool lightSensorLux(float& lux);     // последнее измерение; false — нет датчика или данных
void lightSensorPrintInfo();         // команда light
