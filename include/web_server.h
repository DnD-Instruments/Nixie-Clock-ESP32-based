#pragma once

// Веб-интерфейс (docs/WEB_UI_SPEC.md). Страница вшита в прошивку (gzip), данные — /api/state,
// действия — POST /api/cmd с той же строкой, что набирается в терминале.

void webInit();
void webProcess();   // из loop()
void webRequestRestart(uint32_t delayMs);   // перезагрузка после отправки ответа веба
