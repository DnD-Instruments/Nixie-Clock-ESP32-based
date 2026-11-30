#include "fw_descriptor.h"

#include "config.h"           // ClockType, Nix6OutputMode, UiControlMode — нужны макросу профилей
#include "profiles.h"
#include "version.h"          // генерируется из device_card.json
#include "version_config.h"

#include <esp_partition.h>
#include <cstring>

#define FW_DESC_PROFILE(name, pid, hw, type, digits, nix6, cfg, audio, ir, ui) {pid, hw},

namespace {

constexpr FwDescProfile kProfiles[] = { FW_PROFILES(FW_DESC_PROFILE) };
constexpr size_t kProfileCount = sizeof(kProfiles) / sizeof(kProfiles[0]);
static_assert(kProfileCount <= FW_DESC_MAX_PROFILES, "FW_DESC_MAX_PROFILES слишком мал");

template <size_t... I>
struct Seq {};
template <size_t N, size_t... I>
struct MakeSeq : MakeSeq<N - 1, N - 1, I...> {};
template <size_t... I>
struct MakeSeq<0, I...> { using type = Seq<I...>; };

template <size_t... I>
constexpr FwDescriptor makeDescriptor(Seq<I...>) {
    return FwDescriptor{
        FW_DESC_MAGIC,
        1,
        static_cast<uint16_t>(FW_PRODUCT_ID),
        static_cast<uint8_t>(FW_MATURITY_ID),
        static_cast<uint8_t>(kProfileCount),
        static_cast<uint32_t>(FW_VERSION_U32),
        static_cast<uint16_t>(CFG_CONTRACT_VERSION),
        0,
        {kProfiles[I]...},
        FW_VERSION_FULL};
}

}  // namespace

// used — чтобы компоновщик не выбросил дескриптор: его читает OTA нового образа извне.
__attribute__((used)) const FwDescriptor g_fwDescriptor =
    makeDescriptor(MakeSeq<kProfileCount>::type{});

const FwDescriptor& fwDescriptorSelf() {
    return g_fwDescriptor;
}

bool fwDescriptorFindInPartition(const void* partitionPtr, size_t imageSize, FwDescriptor& out) {
    const esp_partition_t* part = static_cast<const esp_partition_t*>(partitionPtr);
    if (part == nullptr) return false;
    if (imageSize == 0 || imageSize > part->size) imageSize = part->size;

    // Сигнатуру сравниваем с собственным дескриптором (а не с литералом), чтобы она
    // встречалась в образе ровно один раз — внутри дескриптора.
    const char* magic = g_fwDescriptor.magic;
    constexpr size_t kMagicLen = sizeof(g_fwDescriptor.magic);
    constexpr size_t kChunk = 4096;
    static uint8_t buf[kChunk + sizeof(FwDescriptor)];

    for (size_t offset = 0; offset < imageSize; offset += kChunk) {
        const size_t toRead = min(sizeof(buf), static_cast<size_t>(part->size - offset));
        if (esp_partition_read(part, offset, buf, toRead) != ESP_OK) return false;
        const size_t scanEnd = min(kChunk, toRead >= kMagicLen ? toRead - kMagicLen + 1 : 0);
        for (size_t i = 0; i < scanEnd; i += 4) {  // дескриптор выровнен на 4
            if (memcmp(buf + i, magic, kMagicLen) != 0) continue;
            if (i + sizeof(FwDescriptor) > toRead) return false;
            memcpy(&out, buf + i, sizeof(FwDescriptor));
            return out.layout == 1 && out.profile_count <= FW_DESC_MAX_PROFILES;
        }
    }
    return false;
}
