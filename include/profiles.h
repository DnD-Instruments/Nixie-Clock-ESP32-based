#pragma once

// Единый список профилей совместимости прошивки (COMPATIBILITY §2, §6).
// Из него строятся и таблица привязки поведения (platform_profile.cpp), и дескриптор образа
// (fw_descriptor.cpp), по которому OTA проверяет, подходит ли новый образ этому устройству.
// Должен совпадать с profiles в device_card.json (анкета device_card.py release).
//
// X(имя, изделие, плата, тип часов, разрядов, режим Nix6, модули настраиваются, аудио, IR, управление)
#define FW_PROFILES(X)                                                                            \
    /* 801 SIX IN-12 на макете 0.1: 74HC595 + 6×К155ИД1, СЕК-МИН-ЧАС-СЛУЖ с инверсией нибблов */ \
    X("801_0.1", 0x0321, 0x0100, CLOCK_TYPE_NIXIE, 6, NIX6_OUTPUT_REVERSE_INVERT,                \
      true, true, false, UI_CONTROL_BUTTON_ONLY)  /* энкодера на макете нет, только кнопка GPIO7 */

// Совместимость платы: мажор + исполнение (маска 0xF00F); у макетов и истории (x = 0)
// различается и y (маска 0xFF0F) — VERSIONING §7.
inline bool fwHwRevisionMatches(uint16_t device, uint16_t profile) {
    const uint16_t mask = ((profile & 0xF000) == 0) ? 0xFF0F : 0xF00F;
    return (device & mask) == (profile & mask);
}
