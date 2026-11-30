#pragma once

// Сетевой менеджер (docs/WEB_UI_SPEC.md §3).
// WiFi включён постоянно и принадлежит менеджеру: подключение к сети 1/2 идёт в фоне
// (loop не блокируется), нет связи — своя точка доступа с порталом (страница настроек),
// связь появилась — точка доступа гаснет через минуту. mDNS: <имя>.local.
// Синхронизация времени и OTA пользуются уже поднятым соединением и WiFi не выключают.

#include <Arduino.h>

void netInit();
void netProcess();                 // из loop()

bool netIsConnected();
bool netIsApActive();
const char* netHostname();         // nixie-xxxx
const char* netApSsid();           // Nixie-801-XXXX
String netIpString();              // IP в сети (или пусто)
String netApIpString();            // IP точки доступа (или пусто)
int netRssi();
String netConnectedSsid();

// После смены сети в настройках: переподключиться, начиная со слота slot (1/2),
// и сообщить результат в консоль (ПОДКЛЮЧЕНО / НЕ ПОДКЛЮЧИЛОСЬ + причина).
void netReconnect(uint8_t slot);
void netApOn();                    // открыть точку доступа вручную (команда ap on)
void netPrintStatus();             // команда net
