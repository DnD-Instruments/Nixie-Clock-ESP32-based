#include "console_io.h"
#include "identity.h"

#include <Preferences.h>
#include <cstring>

// Хранение: NVS-раздел cfg_nvs (не затирается при OTA и сбросе настроек), пространство «identity»,
// три копии записи с magic + CRC32. При старте берём первую целую копию и чиним остальные
// (MEMORY_PROTECTION §6). Сброс к заводским настройкам (setDefaultConfig) сюда не заходит.

namespace {

constexpr const char* kPartition = "cfg_nvs";
constexpr const char* kNamespace = "identity";
constexpr const char* kKeys[] = {"id0", "id1", "id2"};
constexpr size_t kCopies = sizeof(kKeys) / sizeof(kKeys[0]);
constexpr uint32_t kMagic = 0x544E4449;  // "IDNT"
constexpr uint16_t kLayout = 1;

struct IdentityRecord {
    uint32_t magic;
    uint16_t layout;
    uint16_t product_id;
    uint16_t hw_revision;
    uint16_t mech_revision;
    uint8_t  crypto_scheme;
    uint8_t  reserved[3];
    char     unit_serial[UNIT_SERIAL_SIZE];
    uint32_t crc;  // CRC32 всех полей выше
};

DeviceIdentity g_identity = {
    CFG_DEVICE_PRODUCT_ID_DEFAULT, CFG_HW_REVISION_DEFAULT, CFG_MECH_REVISION_DEFAULT,
    CFG_CRYPTO_SCHEME_DEFAULT, ""
};
IdentityState g_state = IDENTITY_UNPROVISIONED;
bool g_unlocked = false;

uint32_t crc32(const uint8_t* data, size_t len) {
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i) {
        crc ^= data[i];
        for (int b = 0; b < 8; ++b) {
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
        }
    }
    return ~crc;
}

uint32_t recordCrc(const IdentityRecord& r) {
    return crc32(reinterpret_cast<const uint8_t*>(&r), offsetof(IdentityRecord, crc));
}

bool recordValid(const IdentityRecord& r) {
    return r.magic == kMagic && r.layout == kLayout && r.crc == recordCrc(r);
}

IdentityRecord toRecord(const DeviceIdentity& id) {
    IdentityRecord r;
    memset(&r, 0, sizeof(r));
    r.magic = kMagic;
    r.layout = kLayout;
    r.product_id = id.product_id;
    r.hw_revision = id.hw_revision;
    r.mech_revision = id.mech_revision;
    r.crypto_scheme = id.crypto_scheme;
    strlcpy(r.unit_serial, id.unit_serial, sizeof(r.unit_serial));
    r.crc = recordCrc(r);
    return r;
}

void fromRecord(const IdentityRecord& r, DeviceIdentity& id) {
    id.product_id = r.product_id;
    id.hw_revision = r.hw_revision;
    id.mech_revision = r.mech_revision;
    id.crypto_scheme = r.crypto_scheme;
    strlcpy(id.unit_serial, r.unit_serial, sizeof(id.unit_serial));
}

bool openPrefs(Preferences& p, bool readOnly) {
    if (p.begin(kNamespace, readOnly, kPartition)) return true;
    return p.begin(kNamespace, readOnly);  // раздела нет — как и конфиг, падаем на основной NVS
}

void formatRevision(uint16_t rev, char* out, size_t outSize) {
    const uint8_t n[4] = {
        static_cast<uint8_t>((rev >> 12) & 0xF), static_cast<uint8_t>((rev >> 8) & 0xF),
        static_cast<uint8_t>((rev >> 4) & 0xF), static_cast<uint8_t>(rev & 0xF)
    };
    int parts = 3;
    while (parts > 1 && n[parts - 1] == 0) --parts;  // нулевой хвост не пишется
    size_t pos = 0;
    for (int i = 0; i < parts && pos < outSize; ++i) {
        pos += snprintf(out + pos, outSize - pos, i ? ".%u" : "%u", n[i]);
    }
    if (n[3] != 0 && pos < outSize) {
        snprintf(out + pos, outSize - pos, "-%u", n[3]);
    }
}

}  // namespace

void identityInit() {
    Preferences prefs;
    if (!openPrefs(prefs, false)) {
        Console.print("\n[ID][ERR] NVS идентичности недоступна — заводские значения");
        g_state = IDENTITY_UNPROVISIONED;
        return;
    }

    IdentityRecord copies[kCopies];
    bool valid[kCopies] = {false};
    int good = -1;
    for (size_t i = 0; i < kCopies; ++i) {
        memset(&copies[i], 0, sizeof(copies[i]));
        if (prefs.getBytesLength(kKeys[i]) == sizeof(IdentityRecord)) {
            prefs.getBytes(kKeys[i], &copies[i], sizeof(IdentityRecord));
            valid[i] = recordValid(copies[i]);
        }
        if (valid[i] && good < 0) good = static_cast<int>(i);
    }

    if (good < 0) {
        g_state = IDENTITY_UNPROVISIONED;
        Console.print("\n[ID][WARN] Идентичность не записана — работаем на заводских значениях");
        prefs.end();
        return;
    }

    fromRecord(copies[good], g_identity);
    g_state = IDENTITY_OK;
    for (size_t i = 0; i < kCopies; ++i) {
        const bool same = valid[i] && memcmp(&copies[i], &copies[good], sizeof(IdentityRecord)) == 0;
        if (!same) {
            prefs.putBytes(kKeys[i], &copies[good], sizeof(IdentityRecord));
            g_state = IDENTITY_REPAIRED;
        }
    }
    prefs.end();
    if (g_state == IDENTITY_REPAIRED) {
        Console.print("\n[ID][WARN] Часть копий идентичности была повреждена — восстановлена");
    }
}

const DeviceIdentity& identityGet() { return g_identity; }
IdentityState identityState() { return g_state; }

const char* identityStateName(IdentityState s) {
    switch (s) {
        case IDENTITY_OK: return "записана";
        case IDENTITY_REPAIRED: return "записана (копии восстановлены)";
        case IDENTITY_UNPROVISIONED: return "НЕ ЗАПИСАНА (заводские значения)";
        default: return "?";
    }
}

void identityUnlock() { g_unlocked = true; }
bool identityIsUnlocked() { return g_unlocked; }

bool identityWrite(const DeviceIdentity& id) {
    if (g_state != IDENTITY_UNPROVISIONED && !g_unlocked) {
        Console.print("\n[ID][ERR] Идентичность уже записана: сначала unlock");
        return false;
    }
    Preferences prefs;
    if (!openPrefs(prefs, false)) return false;
    const IdentityRecord rec = toRecord(id);
    bool ok = true;
    for (size_t i = 0; i < kCopies; ++i) {
        ok = (prefs.putBytes(kKeys[i], &rec, sizeof(rec)) == sizeof(rec)) && ok;
    }
    prefs.end();
    if (ok) {
        g_identity = id;
        g_state = IDENTITY_OK;
    }
    g_unlocked = false;  // unlock — на одну запись
    return ok;
}

bool identityWriteSerial(const char* pin) {
    if (g_identity.unit_serial[0] != '\0' && !g_unlocked) {
        Console.print("\n[ID][ERR] PIN уже записан: для смены сначала unlock");
        return false;
    }
    if (g_state == IDENTITY_UNPROVISIONED) {
        Console.print("\n[ID][WARN] Идентичность не записана: PIN записывается вместе с заводскими значениями");
    }
    DeviceIdentity id = g_identity;
    strlcpy(id.unit_serial, pin, sizeof(id.unit_serial));
    const bool wasUnlocked = g_unlocked;
    g_unlocked = true;  // запись одного поля разрешена правилом выше
    const bool ok = identityWrite(id);
    if (!ok) g_unlocked = wasUnlocked;
    return ok;
}

void identityFormatHw(uint16_t rev, char* out, size_t outSize) { formatRevision(rev, out, outSize); }
void identityFormatMech(uint16_t rev, char* out, size_t outSize) { formatRevision(rev, out, outSize); }

bool identityParseRevision(const String& text, uint16_t& out) {
    String s = text;
    s.trim();
    if (s.length() == 0) return false;
    uint8_t variant = 0;
    const int dash = s.indexOf('-');
    if (dash >= 0) {
        const String v = s.substring(dash + 1);
        if (v.length() == 0 || v.toInt() < 0 || v.toInt() > 15) return false;
        for (size_t i = 0; i < v.length(); ++i) if (!isDigit(v[i])) return false;
        variant = static_cast<uint8_t>(v.toInt());
        s = s.substring(0, dash);
    }
    uint8_t parts[3] = {0, 0, 0};
    int idx = 0;
    int start = 0;
    while (true) {
        const int dot = s.indexOf('.', start);
        const String part = (dot < 0) ? s.substring(start) : s.substring(start, dot);
        if (part.length() == 0 || idx >= 3) return false;
        for (size_t i = 0; i < part.length(); ++i) if (!isDigit(part[i])) return false;
        const long val = part.toInt();
        if (val < 0 || val > 15) return false;
        parts[idx++] = static_cast<uint8_t>(val);
        if (dot < 0) break;
        start = dot + 1;
    }
    out = static_cast<uint16_t>((parts[0] << 12) | (parts[1] << 8) | (parts[2] << 4) | variant);
    return true;
}

bool identityParseProductId(const String& text, uint16_t& out) {
    String s = text;
    s.trim();
    s.toLowerCase();
    if (s.length() == 0) return false;
    char* end = nullptr;
    const unsigned long v = s.startsWith("0x") ? strtoul(s.c_str() + 2, &end, 16)
                                               : strtoul(s.c_str(), &end, 10);
    if (end == nullptr || *end != '\0' || v == 0 || v > 0xFFFF) return false;
    out = static_cast<uint16_t>(v);
    return true;
}

bool identityValidateSerial(const String& text) {
    if (text.length() == 0) return true;  // макет — без PIN (SERIAL_NUMBERS: E = 0 занято)
    if (text.length() >= UNIT_SERIAL_SIZE) return false;
    int dashes = 0;
    for (size_t i = 0; i < text.length(); ++i) {
        const char c = text[i];
        if (c == '-') { ++dashes; continue; }
        const bool digit = (c >= '0' && c <= '9');
        const bool letter = (c >= 'A' && c <= 'Z') && c != 'I' && c != 'O' && c != 'Q';
        if (!digit && !letter) return false;
    }
    return dashes <= 1 && text[0] != '-';
}
