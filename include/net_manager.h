#pragma once

// Сетевой менеджер (docs/WEB_UI.md).
// WiFi включён постоянно и принадлежит менеджеру: подключение к сети 1/2 идёт в фоне
// (loop не блокируется). Точка доступа с порталом (страница настроек) поднимается при включении
// и работает config.ap_minutes минут после включения и после последнего действия через неё
// (0 — без ограничения), есть связь с сетью или нет. Сама снова не открывается (только при
// следующем включении или командой ap on). mDNS: <имя>.local.
// Синхронизация времени и OTA пользуются уже поднятым соединением и WiFi не выключают.

#include <Arduino.h>

void netInit();
void netProcess();                 // из loop()

bool netIsConnected();
bool netIsApActive();
const char* netHostname();         // nixie-<код изделия>-<дата и номер из PIN>, напр. nixie-801-6c11
const char* netApSsid();           // Nixie-<то же>, напр. Nixie-801-6C11
String netIpString();              // IP в сети (или пусто)
String netApIpString();            // IP точки доступа (или пусто)
int netRssi();
String netConnectedSsid();

// После смены сети в настройках: переподключиться, начиная со слота slot (1/2),
// и сообщить результат в консоль (ПОДКЛЮЧЕНО / НЕ ПОДКЛЮЧИЛОСЬ + причина).
void netReconnect(uint8_t slot);
void netApOn();                    // открыть точку доступа вручную (команда ap on)
void netApActivity();              // действие через точку доступа (запрос веба, подключение): отсчёт заново
int32_t netApSecondsLeft();        // до выключения точки доступа; -1 — без ограничения
bool netApMinutesValid(long m);    // 0, 5, 10, 15, 30, 45, 60
void netPrintStatus();             // команда net
