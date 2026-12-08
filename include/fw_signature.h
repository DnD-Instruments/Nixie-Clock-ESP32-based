#pragma once
#include <stdint.h>

// Подпись прошивки (стандарт CRYPTO, схема open). Сборка дописывает в конец образа подпись
// ECDSA P-256 (scripts/sign_image.py); часы после старта в фоне проверяют подпись своего образа
// открытыми ключами из include/fw_pubkeys.h. Схема open — проверка добровольная: неподписанная
// или чужая прошивка работает, но это видно в diag и в журнале. Ничего не блокируется, eFuse не трогается.
enum FwSigState : uint8_t {
    FWSIG_CHECKING,   // проверка идёт (первые ~20 с после старта)
    FWSIG_OK,         // подпись верна, ключ fwSignatureKeyId()
    FWSIG_NONE,       // подписи нет (сборка без ключа или чужая)
    FWSIG_BAD,        // подпись есть, но не сходится или ключ неизвестен
    FWSIG_ERROR,      // не удалось прочитать образ
};

void fwSignatureStart();          // в конце setup()
FwSigState fwSignatureState();
uint8_t fwSignatureKeyId();
const char* fwSignatureText();    // для diag и веба
