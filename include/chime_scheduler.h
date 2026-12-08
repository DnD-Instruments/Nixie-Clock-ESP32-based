#pragma once

#include <time.h>

// Обработка расписания боя (планирование на отметках 00/15/30/45).
void chimeSchedulerOnTick(const tm& localTm);

// Неблокирующее обслуживание очереди воспроизведения боя.
void chimeSchedulerService();

// Сброс внутреннего состояния планировщика.
void chimeSchedulerReset();

// Снять недоигранную серию боя (новый звук от пользователя или будильник важнее)
void chimeSchedulerCancel();
bool chimeSchedulerIsBusy();   // идёт или ждёт серия боя

// «Прослушать»: бой наступающего часа по текущему режиму (четверти + удары). Возвращает часы (1..12) или 0.
uint8_t chimeSchedulerPreviewNextHour(const tm& localTm);
// «Прослушать» мелодию 12-часового боя (без неё — 12 ударов)
void chimeSchedulerPreviewNoon();

// Текущее состояние планировщика боя.
bool bellSchedulerIsEnabled();
bool bellSchedulerIsWindowActive(const tm& localTm);
bool bellSchedulerIsActiveNow(const tm& localTm);
