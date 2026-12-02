#include "console_io.h"
#include "lamp_counter.h"

#include <Preferences.h>
#include <cstddef>

namespace {

constexpr const char* kNs = "lamps";
constexpr const char* kKeys[2] = {"lamp0", "lamp1"};
constexpr const char* kPartition = "cfg_nvs";
constexpr uint32_t kMagic = 0x4C414D50;   // LAMP
constexpr uint32_t kSavePeriodS = 300;     // как у моточасов: раз в 5 минут

struct LampRecord {
    uint32_t magic;
    uint32_t sequence;
    uint64_t permilleSeconds;   // Σ яркость(‰) за каждую секунду свечения; /1000/3600 = часы на 100%
    uint32_t resetDateYmd;
    uint32_t crc;
};

LampRecord g_rec = {};
bool g_ready = false;
uint8_t g_nextSlot = 0;
uint32_t g_unsaved = 0;

uint32_t crcOf(const LampRecord& r) {
    uint32_t h = 2166136261u;   // FNV-1a по байтам до поля crc
    const uint8_t* p = reinterpret_cast<const uint8_t*>(&r);
    for (size_t i = 0; i < offsetof(LampRecord, crc); ++i) { h ^= p[i]; h *= 16777619u; }
    return h;
}

bool openPrefs(Preferences& prefs, bool readOnly) {
    return prefs.begin(kNs, readOnly, kPartition) || prefs.begin(kNs, readOnly);
}

}  // namespace

void lampCounterInit() {
    Preferences prefs;
    if (!openPrefs(prefs, true)) {
        g_rec = {kMagic, 0, 0, 0, 0};
        g_ready = true;
        return;
    }
    LampRecord best = {};
    bool found = false;
    for (uint8_t i = 0; i < 2; ++i) {
        LampRecord r = {};
        if (prefs.getBytesLength(kKeys[i]) != sizeof(r)) continue;
        if (prefs.getBytes(kKeys[i], &r, sizeof(r)) != sizeof(r)) continue;
        if (r.magic != kMagic || r.crc != crcOf(r)) continue;
        if (!found || r.sequence > best.sequence) {
            best = r;
            found = true;
            g_nextSlot = static_cast<uint8_t>(1 - i);
        }
    }
    prefs.end();
    g_rec = found ? best : LampRecord{kMagic, 0, 0, 0, 0};
    g_ready = true;
}

bool lampCounterSaveNow() {
    if (!g_ready) return false;
    Preferences prefs;
    if (!openPrefs(prefs, false)) return false;
    g_rec.sequence += 1;
    g_rec.crc = crcOf(g_rec);
    const bool ok = prefs.putBytes(kKeys[g_nextSlot], &g_rec, sizeof(g_rec)) == sizeof(g_rec);
    prefs.end();
    if (ok) {
        g_nextSlot = static_cast<uint8_t>(1 - g_nextSlot);   // чередуем копии: сбой записи не губит обе
        g_unsaved = 0;
    }
    return ok;
}

void lampCounterOnSecond(bool lit, uint16_t brightnessPermille) {
    if (!g_ready) return;
    if (lit) g_rec.permilleSeconds += brightnessPermille > 1000 ? 1000 : brightnessPermille;
    if (++g_unsaved >= kSavePeriodS) (void)lampCounterSaveNow();
}

bool lampCounterReset(uint32_t dateYmd) {
    if (!g_ready) return false;
    g_rec.permilleSeconds = 0;
    g_rec.resetDateYmd = dateYmd;
    const bool ok = lampCounterSaveNow() && lampCounterSaveNow();   // обе копии — уже нулевые
    Console.println(ok ? "[LAMPS] Наработка ламп обнулена (замена ламп)" : "[LAMPS][ERR] Не удалось сохранить");
    return ok;
}

float lampCounterHours() {
    return static_cast<float>(g_rec.permilleSeconds) / 1000.0f / 3600.0f;
}

uint32_t lampCounterResetDate() {
    return g_rec.resetDateYmd;
}
