#pragma once

#include <stdint.h>

// Наработка ламп, приведённая к 100% яркости («расход тонера»): каждую секунду, пока лампы
// горят, прибавляется текущая яркость (‰). 1 час на 30% = 0,3 ч наработки.
// Моточасы («кол-во страниц») — отдельно, в runtime_counter, и сбрасываются только по кабелю;
// наработка ламп сбрасывается кнопкой «Замена ламп» в Сервисе.
// Хранится в своей записи NVS (две копии + CRC), запись моточасов не трогается.

void lampCounterInit();
void lampCounterOnSecond(bool lit, uint16_t brightnessPermille);   // из секундного тика
bool lampCounterSaveNow();
bool lampCounterReset(uint32_t dateYmd);   // замена ламп: обнулить, запомнить дату
float lampCounterHours();                  // приведённые к 100% часы
uint32_t lampCounterResetDate();           // YYYYMMDD последней замены, 0 — не отмечалась
