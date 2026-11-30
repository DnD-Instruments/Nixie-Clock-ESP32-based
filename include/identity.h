#pragma once

// Идентичность устройства — стандарт { standarts }:
//   VERSIONING §2, §7, §8 (PRODUCT_ID, HW_REVISION, MECH_REVISION),
//   CRYPTO §4.1 (UNIT_SERIAL), MEMORY_PROTECTION §6 (N копий + CRC + автопочинка).
// Пишется однократно при производстве сервисной командой (инженерное меню → «Идентичность»),
// переживает сброс к заводским настройкам и OTA (отдельный NVS-раздел cfg_nvs).

#include <Arduino.h>

// Заводские значения для устройства без записанной идентичности (VERSIONING §7:
// CFG_HW_REVISION_DEFAULT / CFG_MECH_REVISION_DEFAULT). Дом прошивки — 801 SIX IN-12.
#define CFG_DEVICE_PRODUCT_ID_DEFAULT  0x0321   // 801
#define CFG_HW_REVISION_DEFAULT        0x0100   // плата 0.1 — макет
#define CFG_MECH_REVISION_DEFAULT      0x1100   // механика v.1.1
#define CFG_CRYPTO_SCHEME_DEFAULT      0        // open (CRYPTO §1)

#define UNIT_SERIAL_SIZE 24

struct DeviceIdentity {
    uint16_t product_id;     // номер изделия из реестра PRODUCTS (801 -> 0x0321)
    uint16_t hw_revision;    // 0xXYZN
    uint16_t mech_revision;  // 0xMCRN
    uint8_t  crypto_scheme;  // 0 open, 1 signed-soft, 2 locked
    char     unit_serial[UNIT_SERIAL_SIZE];  // PIN (SERIAL_NUMBERS §2); у макета — пусто
};

enum IdentityState : uint8_t {
    IDENTITY_OK = 0,          // все копии целы
    IDENTITY_REPAIRED,        // часть копий была битой — восстановлены
    IDENTITY_UNPROVISIONED    // не записана: работаем на заводских значениях (ожидаемо на чистом чипе)
};

void identityInit();
const DeviceIdentity& identityGet();
IdentityState identityState();
const char* identityStateName(IdentityState s);

// Запись идентичности. Если она уже записана, нужен unlock (identityUnlock) — иначе отказ.
bool identityWrite(const DeviceIdentity& id);
// Запись только PIN (UNIT_SERIAL). Пока PIN не задан — без unlock (однократно); сменить
// заданный PIN — только после unlock. Остальные поля записи не меняются.
bool identityWriteSerial(const char* pin);
void identityUnlock();
bool identityIsUnlocked();

// Представление человеку (VERSIONING §6): нулевой хвост не пишется, исполнение — через «-».
void identityFormatHw(uint16_t rev, char* out, size_t outSize);    // 0x0100 -> "0.1"
void identityFormatMech(uint16_t rev, char* out, size_t outSize);  // 0x1100 -> "1.1"
// Разбор ввода: принимаются обе формы («4.1» и «4.1.0»), исполнение — «-n».
bool identityParseRevision(const String& text, uint16_t& out);
bool identityParseProductId(const String& text, uint16_t& out);   // «801» (номер изделия) или «0x0321»
bool identityValidateSerial(const String& text);                   // алфавит PIN, без I O Q
