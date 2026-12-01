#pragma once

// Журнал (docs/MENU_MAP.md §8).
// 1) Оперативный — кольцевой буфер последних ~16 КБ вывода консоли с отметкой времени работы.
//    Заполняется сам: весь вывод идёт через Console. Пропадает при перезагрузке.
// 2) Ошибки во флеше — последние 30 событий ERR/WARN и причины аварийных перезагрузок
//    (сбой программы, сторож, просадка питания) + отметка о сохранённом coredump. Пишется только при
//    событии, переживает перезагрузку и обновление.

#include <Arduino.h>

void eventLogInit();          // при старте: причина перезагрузки, coredump
void eventLogProcess();       // из loop(): сохранить накопленные ошибки во флеш (не из чужих задач)

// Вызывается из ConsoleIO для каждого байта вывода
void eventLogFeed(const uint8_t* data, size_t len);

void eventLogPrintRecent(size_t maxBytes = 16384);   // команда log
void eventLogPrintErrors();                          // команда log err
void eventLogClearErrors();                          // команда log clear
