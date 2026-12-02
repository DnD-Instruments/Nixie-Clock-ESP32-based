#pragma once

#include <Arduino.h>

// Подсветка: лента WS2812B на LED_STRIP_PIN (RMT).
// Яркость ленты вычисляемая: уставка (при лампах на 100%) x текущая яркость ламп, поэтому лента
// темнеет и светлеет вместе с лампами и гаснет вместе с ними. Обнаружить ленту нельзя —
// наличие задаёт флаг модуля (svc rgb 1). Светодиодов всегда по одному на лампу: число из профиля изделия.

#define LED_STRIP_MAX 8   // с запасом: у семейства не больше 6 ламп

uint8_t ledStripCount();                              // светодиодов = ламп
void ledStripDefaults();                              // значения полей config.led_*
void ledStripService();                               // из loop()
void ledStripOff();                                   // погасить немедленно (авария питания)
uint16_t ledStripEffectivePermille();                 // фактическая яркость ленты сейчас
void ledStripPrintInfo();
bool ledStripCommand(const String& lowerCmd);         // rgb …
bool ledStripServiceCommand(const String& lowerArg);  // svc rgb …
