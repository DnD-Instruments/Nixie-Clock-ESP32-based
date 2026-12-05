#pragma once

#include <Arduino.h>

// Только обработка базовых команд, меню отдельно
void handleCommand(String command);

// Сон дисплея (main.cpp). Гашение идёт по интервалам расписания; действие пользователя
// (кнопка, энкодер, веб, disp wake) будит лампы до начала следующего интервала активности.
bool displayWakeByUser(const char* source);   // true — лампы были погашены и разбужены
void displayReturnToSchedule();               // снова гасить по расписанию
void displaySleepState(bool& scheduleActive, bool& userWake);
bool displayLampsOn();                         // лампы сейчас горят (с учётом минутной сверки)
void displayPreviewBacklight();                // настройка подсветки при погашенных лампах: зажечь на 5 с
bool displayPreviewOn();                       // лампы горят 5 с из-за настройки подсветки
bool displayGoingToSleep();                    // идёт уход в сон: антиотравление / затухание
void displaySetTickDivider(uint8_t n);          // проверка мерцания: такт ламп реже в n раз (1 — обычный, 0,5 мс)
void displayJitterReport();                     // disp jitter: замер такта ламп (и сброс)
bool vacationActive();                          // режим отпуска: лампы, подсветка, звук и датчики выключены
void vacationSet(bool on, const char* source);  // вкл — из веба/командой; выкл — ещё кнопкой и энкодером
bool displayBootShow();                        // включение в часы сна: лампы 5 с, затем затухание
void printHelp();
void printSystemInfo();
void printSettings();
void printESP32Info();