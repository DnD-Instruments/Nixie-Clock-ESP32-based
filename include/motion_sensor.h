#pragma once

// Датчик движения (макет 0.1: GPIO17, свободная нога кнопки энкодера; энкодер не распаян).
// Высокий уровень — движение. Пока лампы погашены по расписанию, движение включает их на
// config.motion_minutes (или до следующего интервала активности). Команды: pir, pir time N|cycle.

#include <Arduino.h>

constexpr uint8_t MOTION_MIN_CYCLE = 255;   // «до следующего интервала активности»

void motionInit();
void motionService();              // из loop()
bool motionAvailable();            // нога датчика свободна (энкодер выключен профилем)
bool motionNow();                  // сейчас движение
uint32_t motionCount();            // срабатываний после включения
bool motionMinutesValid(uint8_t m);
bool motionHandleCommand(const String& lowerCommand);

// В main.cpp: движение замечено (на каждом опросе, пока датчик видит движение)
void displayMotionSeen();
int32_t displayMotionSecondsLeft();   // сколько ещё лампы горят по движению; -1 — не по движению
