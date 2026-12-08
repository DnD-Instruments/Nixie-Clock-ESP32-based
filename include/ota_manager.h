#pragma once

#include <Arduino.h>
#include "config.h"

void otaInit();
bool otaEnable(uint32_t windowMs = OTA_WINDOW_MS);
void otaDisable();
// Постоянная OTA: true (по умолчанию) — открыта всегда, пока есть сеть; ota off выключает до ota on.
void otaSetAuto(bool on);
void otaApplyPassword();   // применить новый пароль доступа к OTA сразу
void otaProcess();

// Колбэк вызывается в момент старта OTA-передачи (ArduinoOTA.onStart).
void otaSetTransferStartCallback(void (*callback)());

// Вызывать в конце setup(): подтверждает новую прошивку после OTA или откатывает её.
void otaConfirmRunningImage();
void otaConfirmService();      // из loop(): подтвердить новую прошивку после 2 мин работы
void otaConfirmIfPending();    // перед плановой перезагрузкой: работала — значит рабочая

// Образ записан другим путём (загрузка через браузер, Update.end): та же проверка, что у OTA —
// изделие, плата, anti-downgrade. false — загрузка возвращена на текущий раздел.
bool otaVerifyUploadedImage(size_t imageSize);

bool otaIsEnabled();
bool otaIsBusy();
uint32_t otaSecondsLeft();
