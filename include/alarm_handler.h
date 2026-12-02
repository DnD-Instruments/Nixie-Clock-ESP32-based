#pragma once
#include <Arduino.h>
#include <time.h>

bool setAlarm(uint8_t alarmNum, const String &timeStr);
bool setAlarmMelody(uint8_t alarmNum, uint8_t melody);
bool setAlarmOnceMode(uint8_t alarmNum, bool once);
bool setAlarmDaysMask(uint8_t alarmNum, uint8_t daysMask);
void checkAlarms();
void checkAlarmsAtTick(time_t now_utc, const tm& local_timeinfo);
bool disableAlarm(uint8_t alarmNum);
bool enableAlarm(uint8_t alarmNum);
void printAlarmStatus();
uint16_t getMinutesToNextAlarm();

// Звонок будильника: минимум минута (короткая мелодия повторяется), снимает серию боя;
// выключается кнопкой или командой al stop
void alarmService();          // из loop()
bool alarmIsRinging();
// Будильник активен: звонит или доигрывает последний трек. Лампы в это время горят на 100%
bool alarmIsActive();
// Лампы нужны будильнику: активен или только что выключен рукой (ещё 15 с видно время)
bool alarmWantsLamps();
void alarmStopRinging();  // Опционально