#pragma once

// Дескриптор образа прошивки: лежит внутри образа и находится по сигнатуре.
// По нему OTA до перезагрузки проверяет новый образ (MEMORY_PROTECTION §4):
// подходит ли он этому изделию и плате (профили), и не старше ли текущей версии (anti-downgrade).

#include <Arduino.h>

#define FW_DESC_MAGIC "\x7f" "NIXFWDESC" "\x01" "v1\xa5" // 15 символов + '\0' = 16 байт
#define FW_DESC_MAX_PROFILES 8

struct FwDescProfile {
    uint16_t product_id;
    uint16_t hw_revision;
};

struct FwDescriptor {
    char          magic[16];
    uint32_t      layout;
    uint16_t      image_product_id;
    uint8_t       maturity;          // 0 dev .. 4 stable
    uint8_t       profile_count;
    uint32_t      fw_version;        // 0xMNNPP
    uint16_t      contract_version;  // 0xMMmm
    uint16_t      reserved;
    FwDescProfile profiles[FW_DESC_MAX_PROFILES];
    char          version_str[48];   // FW_VERSION_FULL — для журнала
};

const FwDescriptor& fwDescriptorSelf();

// Ищет дескриптор в разделе (новый образ). true — найден, копия в out.
bool fwDescriptorFindInPartition(const void* partition /* esp_partition_t* */, size_t imageSize, FwDescriptor& out);
