#include "runtime_counter.h"

#include <Preferences.h>
#include <nvs.h>
#include <cstddef>
#include <cstring>

namespace {

constexpr const char* RUNTIME_NS = "runtime";
constexpr const char* RUNTIME_KEY_A = "rec0";
constexpr const char* RUNTIME_KEY_B = "rec1";
constexpr const char* RUNTIME_PARTITION = "cfg_nvs";
constexpr uint32_t RUNTIME_MAGIC = 0x52544D45; // RTME
constexpr uint32_t RUNTIME_VERSION_V1 = 1;
constexpr uint32_t RUNTIME_VERSION_V2 = 2;
constexpr uint32_t RUNTIME_VERSION = RUNTIME_VERSION_V2;
// Прошивка по USB и аппаратный сброс перезагружают часы без предупреждения: теряется всё,
// что не сохранено. 5 минут — 288 записей по 48 байт в сутки, для NVS это немного.
constexpr uint32_t SAVE_PERIOD_SECONDS = 300;   // 5 минут

struct RuntimeRecordV1 {
    uint32_t magic;
    uint32_t version;
    uint32_t sequence;
    uint32_t bootCount;
    uint64_t totalRunSeconds;
    uint32_t crc;
};

struct RuntimeRecord {
    uint32_t magic;
    uint32_t version;
    uint32_t sequence;
    uint32_t bootCount;
    uint64_t totalRunSeconds;
    uint32_t lastServiceDateYmd;       // YYYYMMDD
    uint64_t lastServiceRunSeconds;    // Моточасы (в секундах) на момент сервиса
    uint32_t crc;
};

Preferences g_prefs;
RuntimeRecord g_state = {};
bool g_initialized = false;
bool g_activeSlotIsA = true;
uint32_t g_unsavedSeconds = 0;
bool g_runtimePrefsFallbackWarned = false;
bool g_lastOpenUsedFallback = false;   // последнее открытие ушло в основной NVS, а не в cfg_nvs
bool g_lastWriteOk = true;
char g_bootSource[48] = "?";

bool beginRuntimePrefs(Preferences& prefs, bool readOnly) {
    if (prefs.begin(RUNTIME_NS, readOnly, RUNTIME_PARTITION)) {
        g_lastOpenUsedFallback = false;
        return true;
    }
    g_lastOpenUsedFallback = true;

    if (!g_runtimePrefsFallbackWarned) {
        g_runtimePrefsFallbackWarned = true;
        Serial.print("\n[SYSTEM][WARN] Раздел cfg_nvs недоступен для runtime, fallback на default NVS");
    }

    return prefs.begin(RUNTIME_NS, readOnly);
}

void migrateLegacyRuntimeIfNeeded() {
    Preferences cfgPrefs;
    if (!cfgPrefs.begin(RUNTIME_NS, false, RUNTIME_PARTITION)) {
        return;
    }

    const size_t cfgLenA = cfgPrefs.getBytesLength(RUNTIME_KEY_A);
    const size_t cfgLenB = cfgPrefs.getBytesLength(RUNTIME_KEY_B);
    if (cfgLenA > 0 || cfgLenB > 0) {
        cfgPrefs.end();
        return;
    }

    Preferences legacyPrefs;
    if (!legacyPrefs.begin(RUNTIME_NS, true)) {
        cfgPrefs.end();
        return;
    }

    bool migratedAny = false;
    const char* keys[2] = {RUNTIME_KEY_A, RUNTIME_KEY_B};
    for (uint8_t i = 0; i < 2; ++i) {
        const char* key = keys[i];
        const size_t len = legacyPrefs.getBytesLength(key);
        if (len != sizeof(RuntimeRecord) && len != sizeof(RuntimeRecordV1)) {
            continue;
        }

        uint8_t raw[sizeof(RuntimeRecord)] = {0};
        const size_t got = legacyPrefs.getBytes(key, raw, len);
        if (got == len) {
            const size_t written = cfgPrefs.putBytes(key, raw, len);
            migratedAny = migratedAny || (written == len);
        }
    }

    legacyPrefs.end();
    cfgPrefs.end();

    if (migratedAny) {
        Serial.print("\n[SYSTEM] Миграция runtime в cfg_nvs завершена");
    }
}

uint32_t fnv1aHash(const uint8_t* bytes, size_t len) {
    uint32_t hash = 2166136261u;
    for (size_t i = 0; i < len; ++i) {
        hash ^= bytes[i];
        hash *= 16777619u;
    }
    return hash;
}

// Контрольная сумма — по байтам ДО поля crc. Раньше длина считалась как sizeof - 4, а из-за
// выравнивания uint64 поле crc лежит не в конце структуры: оно само попадало в сумму, и ни одна
// запись при чтении не проходила проверку — счётчики после каждой перезагрузки начинались с нуля.
uint32_t hashRecordV1(const RuntimeRecordV1& rec) {
    return fnv1aHash(reinterpret_cast<const uint8_t*>(&rec), offsetof(RuntimeRecordV1, crc));
}

uint32_t hashRecordV2(const RuntimeRecord& rec) {
    return fnv1aHash(reinterpret_cast<const uint8_t*>(&rec), offsetof(RuntimeRecord, crc));
}

// Записи, сохранённые до исправления (1.4.1-a и раньше), проверку не проходят. Если целых
// записей нет совсем, такую запись принимаем один раз по сигнатуре и правдоподобным значениям
// и сразу перезаписываем с правильной суммой.
bool isPlausibleLegacyV2(const RuntimeRecord& rec) {
    return rec.magic == RUNTIME_MAGIC && rec.version == RUNTIME_VERSION_V2 &&
           rec.bootCount < 10000000UL && rec.totalRunSeconds < (100ULL * 365 * 24 * 3600) &&
           rec.lastServiceRunSeconds <= rec.totalRunSeconds;
}

bool isValidRecordV1(const RuntimeRecordV1& rec) {
    if (rec.magic != RUNTIME_MAGIC) return false;
    if (rec.version != RUNTIME_VERSION_V1) return false;
    return rec.crc == hashRecordV1(rec);
}

bool isValidRecordV2(const RuntimeRecord& rec) {
    if (rec.magic != RUNTIME_MAGIC) return false;
    if (rec.version != RUNTIME_VERSION_V2) return false;
    return rec.crc == hashRecordV2(rec);
}

bool readRecord(const char* key, RuntimeRecord& out, RuntimeRecord* legacyOut = nullptr) {
    if (!beginRuntimePrefs(g_prefs, true)) {
        return false;
    }

    size_t len = g_prefs.getBytesLength(key);
    if (len == sizeof(RuntimeRecord)) {
        RuntimeRecord rec = {};
        size_t got = g_prefs.getBytes(key, &rec, sizeof(RuntimeRecord));
        g_prefs.end();
        if (got == sizeof(RuntimeRecord) && isValidRecordV2(rec)) {
            out = rec;
            return true;
        }
        if (legacyOut && got == sizeof(RuntimeRecord) && isPlausibleLegacyV2(rec)) {
            *legacyOut = rec;
        }
        return false;
    }

    if (len == sizeof(RuntimeRecordV1)) {
        RuntimeRecordV1 rec = {};
        size_t got = g_prefs.getBytes(key, &rec, sizeof(RuntimeRecordV1));
        g_prefs.end();
        if (got == sizeof(RuntimeRecordV1) && isValidRecordV1(rec)) {
            out.magic = rec.magic;
            out.version = RUNTIME_VERSION_V2;
            out.sequence = rec.sequence;
            out.bootCount = rec.bootCount;
            out.totalRunSeconds = rec.totalRunSeconds;
            out.lastServiceDateYmd = 0;
            out.lastServiceRunSeconds = 0;
            out.crc = 0;
            return true;
        }
        return false;
    }

    g_prefs.end();
    return false;
}

bool writeRecord(const char* key, RuntimeRecord& src) {
    RuntimeRecord rec;
    memset(&rec, 0, sizeof(rec));  // байты выравнивания — нули, сумма воспроизводима
    rec.magic = RUNTIME_MAGIC;
    rec.version = RUNTIME_VERSION;
    rec.sequence = src.sequence;
    rec.bootCount = src.bootCount;
    rec.totalRunSeconds = src.totalRunSeconds;
    rec.lastServiceDateYmd = src.lastServiceDateYmd;
    rec.lastServiceRunSeconds = src.lastServiceRunSeconds;
    rec.crc = hashRecordV2(rec);

    if (!beginRuntimePrefs(g_prefs, false)) {
        return false;
    }

    size_t written = g_prefs.putBytes(key, &rec, sizeof(RuntimeRecord));
    g_prefs.end();
    g_lastWriteOk = (written == sizeof(RuntimeRecord));
    if (!g_lastWriteOk) {
        Serial.printf("\n[RUNTIME][ERR] Не удалось сохранить счётчики (%s)", key);
        return false;
    }
    return true;
}

void writeNextSlot() {
    const bool writeToA = !g_activeSlotIsA;
    const char* key = writeToA ? RUNTIME_KEY_A : RUNTIME_KEY_B;

    RuntimeRecord copy = g_state;
    if (writeRecord(key, copy)) {
        g_activeSlotIsA = writeToA;
        g_unsavedSeconds = 0;
    }
}

bool writeCurrentToNextSlot() {
    const bool nextIsA = !g_activeSlotIsA;
    const char* key = nextIsA ? RUNTIME_KEY_A : RUNTIME_KEY_B;

    RuntimeRecord copy = g_state;
    if (writeRecord(key, copy)) {
        g_activeSlotIsA = nextIsA;
        g_unsavedSeconds = 0;
        return true;
    }

    return false;
}

} // namespace

void runtimeCounterInit() {
    migrateLegacyRuntimeIfNeeded();

    RuntimeRecord recA = {};
    RuntimeRecord recB = {};
    RuntimeRecord legacyA = {};
    RuntimeRecord legacyB = {};
    bool validA = readRecord(RUNTIME_KEY_A, recA, &legacyA);
    bool validB = readRecord(RUNTIME_KEY_B, recB, &legacyB);
    if (!validA && !validB) {
        const bool hasA = isPlausibleLegacyV2(legacyA);
        const bool hasB = isPlausibleLegacyV2(legacyB);
        if (hasA || hasB) {
            const bool useA = hasA && (!hasB || legacyA.sequence >= legacyB.sequence);
            if (useA) { recA = legacyA; validA = true; } else { recB = legacyB; validB = true; }
            Serial.print("\n[RUNTIME] Восстановлена запись прежнего формата (сумма считалась с ошибкой) - перезаписываю");
        }
    }

    if (validA && validB) {
        if (recA.sequence >= recB.sequence) {
            g_state = recA;
            g_activeSlotIsA = true;
        } else {
            g_state = recB;
            g_activeSlotIsA = false;
        }
    } else if (validA) {
        g_state = recA;
        g_activeSlotIsA = true;
    } else if (validB) {
        g_state = recB;
        g_activeSlotIsA = false;
    } else {
        g_state.magic = RUNTIME_MAGIC;
        g_state.version = RUNTIME_VERSION;
        g_state.sequence = 0;
        g_state.bootCount = 0;
        g_state.totalRunSeconds = 0;
        g_state.lastServiceDateYmd = 0;
        g_state.lastServiceRunSeconds = 0;
        g_state.crc = 0;
        g_activeSlotIsA = true;
    }

    const bool loaded = validA || validB;
    snprintf(g_bootSource, sizeof(g_bootSource), "%s, %s",
             loaded ? (g_activeSlotIsA ? "слот A" : "слот B") : "нет данных",
             g_lastOpenUsedFallback ? "основной NVS (fallback!)" : "cfg_nvs");
    nvs_stats_t st = {};
    if (nvs_get_stats(RUNTIME_PARTITION, &st) == ESP_OK) {
        Serial.printf("\n[RUNTIME] cfg_nvs: занято %u, свободно %u записей",
                      static_cast<unsigned>(st.used_entries), static_cast<unsigned>(st.free_entries));
    } else {
        Serial.print("\n[RUNTIME][WARN] cfg_nvs: статистика недоступна (раздел не инициализирован?)");
    }
    Serial.printf("\n[RUNTIME] %s: включений %lu, моточасы %llu с, сервис %lu, запись #%lu",
                  loaded ? (g_activeSlotIsA ? "загружено (слот A)" : "загружено (слот B)")
                         : "НЕТ сохранённых данных — счётчики с нуля",
                  static_cast<unsigned long>(g_state.bootCount),
                  static_cast<unsigned long long>(g_state.totalRunSeconds),
                  static_cast<unsigned long>(g_state.lastServiceDateYmd),
                  static_cast<unsigned long>(g_state.sequence));

    g_state.bootCount += 1;
    g_state.sequence += 1;
    g_unsavedSeconds = 0;
    g_initialized = true;

    writeNextSlot();
}

void runtimeCounterOnSecondTick() {
    if (!g_initialized) {
        return;
    }

    g_state.totalRunSeconds += 1;
    g_unsavedSeconds += 1;

    if (g_unsavedSeconds >= SAVE_PERIOD_SECONDS) {
        g_state.sequence += 1;
        writeNextSlot();
    }
}

bool runtimeCounterSaveNow() {
    if (!g_initialized) {
        return false;
    }

    g_state.sequence += 1;
    return writeCurrentToNextSlot();
}

bool runtimeCounterMarkService(uint32_t serviceDateYmd) {
    if (!g_initialized) {
        return false;
    }

    g_state.lastServiceDateYmd = serviceDateYmd;
    g_state.lastServiceRunSeconds = g_state.totalRunSeconds;
    g_state.sequence += 1;
    return writeCurrentToNextSlot();
}

bool runtimeCounterResetAll() {
    if (!g_initialized) {
        return false;
    }

    g_state.bootCount = 0;
    g_state.totalRunSeconds = 0;
    g_state.lastServiceDateYmd = 0;
    g_state.lastServiceRunSeconds = 0;
    g_state.sequence += 1;
    g_unsavedSeconds = 0;
    return writeCurrentToNextSlot();
}

uint32_t runtimeCounterGetBootCount() {
    return g_state.bootCount;
}

uint64_t runtimeCounterGetTotalRunSeconds() {
    return g_state.totalRunSeconds;
}

float runtimeCounterGetMotorHours() {
    return static_cast<float>(g_state.totalRunSeconds) / 3600.0f;
}

uint32_t runtimeCounterGetUnsavedSeconds() {
    return g_unsavedSeconds;
}

uint32_t runtimeCounterGetLastServiceDate() {
    return g_state.lastServiceDateYmd;
}

uint64_t runtimeCounterGetLastServiceRunSeconds() {
    return g_state.lastServiceRunSeconds;
}

void runtimeCounterPrintDiag() {
    Serial.printf("\n[RUNTIME] При старте: %s", g_bootSource);
    Serial.printf("\n[RUNTIME] Сейчас: запись #%lu, активный слот %s, несохранено %lu с, последняя запись %s",
                  static_cast<unsigned long>(g_state.sequence), g_activeSlotIsA ? "A" : "B",
                  static_cast<unsigned long>(g_unsavedSeconds), g_lastWriteOk ? "OK" : "ОШИБКА");
    const char* keys[2] = {RUNTIME_KEY_A, RUNTIME_KEY_B};
    for (uint8_t i = 0; i < 2; ++i) {
        RuntimeRecord rec = {};
        if (readRecord(keys[i], rec)) {
            Serial.printf("\n[RUNTIME] Слот %c: #%lu, включений %lu, моточасы %llu с, сервис %lu (%llu с)%s",
                          i == 0 ? 'A' : 'B', static_cast<unsigned long>(rec.sequence),
                          static_cast<unsigned long>(rec.bootCount),
                          static_cast<unsigned long long>(rec.totalRunSeconds),
                          static_cast<unsigned long>(rec.lastServiceDateYmd),
                          static_cast<unsigned long long>(rec.lastServiceRunSeconds),
                          g_lastOpenUsedFallback ? " [основной NVS!]" : "");
        } else {
            Serial.printf("\n[RUNTIME] Слот %c: пусто или повреждён", i == 0 ? 'A' : 'B');
        }
    }
    nvs_stats_t st = {};
    if (nvs_get_stats(RUNTIME_PARTITION, &st) == ESP_OK) {
        Serial.printf("\n[RUNTIME] cfg_nvs: занято %u, свободно %u, всего %u записей",
                      static_cast<unsigned>(st.used_entries), static_cast<unsigned>(st.free_entries),
                      static_cast<unsigned>(st.total_entries));
    }
    Serial.println();
}

float runtimeCounterGetLastServiceMotorHours() {
    return static_cast<float>(g_state.lastServiceRunSeconds) / 3600.0f;
}
