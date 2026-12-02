#pragma once

#include <stdint.h>
#include <time.h>

// Подстройка хода DS3231 по NTP (регистр Aging 0x10: 1 единица ≈ 0,1 ppm, «+» замедляет).
// DS3231 в пределах ±1 с от NTP не трогаем — копим уход. Когда уход ≥ 2 с и прошло ≥ 1 суток,
// считаем ppm = уход / интервал, двигаем Aging на 70% от нужного (без раскачки) и выставляем время.

void rtcSetupBatteryMode();                          // DS3231: минимум потребления от батарейки
void rtcCalInit();                                   // прочитать сохранённое и текущий Aging
// NTP получил время: вернуть true, если DS3231 надо выставить (и тогда база отсчёта = ntpUtc)
bool rtcCalOnNtp(time_t ntpUtc);
void rtcCalNoteDsAdjusted(time_t utc, bool fromNtp); // DS3231 выставили: от NTP — новая база, вручную — база неизвестна
int rtcCalAging();                                   // текущее значение регистра Aging
float rtcCalLastPpm();                               // последняя оценка ухода, ppm (+ спешат)
time_t rtcCalLastEval();                             // когда была оценка (UTC), 0 — не было
time_t rtcCalBase();                                 // с какого момента копится уход, 0 — нет базы
void rtcCalPrintInfo();                              // команда rtc cal
