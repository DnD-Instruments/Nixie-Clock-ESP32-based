#include "console_io.h"
#include "audio_task.h"

#include "config.h"
#include "hardware.h"
#include "ota_manager.h"
#include "platform_profile.h"
#include "diag.h"

#include <driver/i2s.h>
#include <SPIFFS.h>
#include <FS.h>
#include <SD.h>
#include <SD_MMC.h>
#include <SPI.h>

#include <cstring>
#include <cctype>

namespace {

constexpr i2s_port_t AUDIO_I2S_PORT = I2S_NUM_0;
constexpr uint32_t AUDIO_SAMPLE_RATE = 16000;
constexpr uint16_t AUDIO_CHUNK_SAMPLES = 256;
constexpr uint8_t AUDIO_TASK_CORE = 1;
// Выше loop() и веб-сервера (1), ниже вывода ламп (5): звук не ждёт обработку запросов
constexpr UBaseType_t AUDIO_TASK_PRIO = 4;
constexpr uint32_t SD_REPROBE_INTERVAL_MS = 60000UL;
QueueHandle_t g_i2sEvtQueue = nullptr;   // события I2S: опустошение DMA (диагностика щелчков)

enum class AudioCommandType : uint8_t {
    PlayFlashFile,
    PlaySdFile,
    PlayTestTone,
    PlaySfx,
    Stop
};

enum class AudioVolumeProfile : uint8_t {
    Notification,
    Alarm,
    Chime,
    Fixed,
    Alarm2
};

struct AudioCommand {
    AudioCommandType type;
    AudioVolumeProfile volumeProfile;
    uint8_t fixedVolumePercent;
    uint16_t freqHz;
    uint16_t durationMs;
    uint8_t sfxId;
    char path[96];
};

struct ToneState {
    bool active = false;
    uint16_t freqHz = 0;
    uint32_t remainingSamples = 0;
    uint32_t phase = 0;
    uint8_t volumePercent = 30;
};

struct WavStreamState {
    bool active = false;
    File file;
    size_t dataBytesRemaining = 0;
    size_t dataBytesTotal = 0;
    uint32_t sampleRate = AUDIO_SAMPLE_RATE;
    uint8_t channels = 1; // 1 = mono, 2 = stereo
    uint8_t volumePercent = 100;
    AudioVolumeProfile profile = AudioVolumeProfile::Fixed;   // громкость на лету — из настроек по профилю
    bool isSdStream = false;
    AudioTestSource source = AudioTestSource::None;
};

static constexpr char FLASH_ALARM_WAV[] = "/alarm_default.wav";
static constexpr char FLASH_CHIMES_WAV[] = "/sfx_hourly_bell.wav";
static constexpr char FLASH_STARTUP_GREETING_WAV[] = "/startup_greeting.wav";
static constexpr char SD_CHIME_HOUR_WAV[] = "/chime_hourly_bell.wav";
static constexpr char SD_CHIME_QUARTER_WAV[] = "/chime_quarter.wav";
static constexpr char SD_STARTUP_GREETING_WAV[] = "/startup_greeting.wav";
static constexpr char SFX_OK[] = "/sfx_ok.wav";
static constexpr char SFX_ERROR[] = "/sfx_error.wav";

static TaskHandle_t g_audioTaskHandle = nullptr;
static volatile bool g_audioTaskRunning = false;
static volatile bool g_audioPlaybackActive = false;
static QueueHandle_t g_audioQueue = nullptr;
static bool g_i2sReady = false;
static bool g_flashFsReady = false;
static bool g_sdReady = false;
static uint32_t g_lastSdProbeMs = 0;
static AudioTestSource g_lastTestSource = AudioTestSource::None;
static SPIClass g_sdSpi(FSPI);
static bool g_sdOnMmc = false;       // карта на блоке SDMMC (1 бит); false — запасной режим SPI

}  // namespace

fs::FS& audioSdFs() { return g_sdOnMmc ? static_cast<fs::FS&>(SD_MMC) : static_cast<fs::FS&>(SD); }
uint64_t audioSdTotalBytes() { return g_sdOnMmc ? SD_MMC.totalBytes() : SD.totalBytes(); }
uint64_t audioSdUsedBytes() { return g_sdOnMmc ? SD_MMC.usedBytes() : SD.usedBytes(); }

namespace {

static uint8_t sdCardType() { return g_sdOnMmc ? SD_MMC.cardType() : SD.cardType(); }
static uint64_t sdCardSize() { return g_sdOnMmc ? SD_MMC.cardSize() : SD.cardSize(); }

// Карта в SD-режиме на тех же дорожках, что и SPI: CLK = SCK, CMD = MOSI, D0 = MISO.
// DAT3 (CS) обязан быть высоким, иначе карта уйдёт в режим SPI. Из SPI в SD карта возвращается
// только после снятия питания: сразу после обновления со старой прошивки сработает запасной SPI.
// Частота SDMMC. Драйвер IDF 4.4 знает только 400, 20000 и 40000 кГц: на «10000» карта молча
// оставалась на 400 кГц (45 КБ/с при нужных 176 — звук рвался). 20 МГц на макете — 900 КБ/с.
// Меняется командой sd mmc <кГц> до перезагрузки.
static uint32_t g_sdMmcKhz = 20000;

static bool mountSdMmc() {
    g_sdSpi.end();
#if LED_STRIP_PIN != SD_SPI_CS_PIN
    pinMode(SD_SPI_CS_PIN, INPUT_PULLUP);
#endif
    pinMode(SD_SPI_MOSI_PIN, INPUT_PULLUP);
    pinMode(SD_SPI_MISO_PIN, INPUT_PULLUP);
    if (!SD_MMC.setPins(SD_SPI_SCK_PIN, SD_SPI_MOSI_PIN, SD_SPI_MISO_PIN)) return false;
    if (!SD_MMC.begin("/sdcard", true, false, g_sdMmcKhz)) {
        SD_MMC.end();
        return false;
    }
    return true;
}

static void applyCommand(const AudioCommand& cmd, ToneState& tone, WavStreamState& wav);

static void invalidateSdMount(const char* reason = nullptr) {
    if (reason && reason[0] != '\0') {
        Console.printf("\n[AUDIO][SD][WARN] %s", reason);
        diagCount(DIAG_SD_FAIL);
    }
    g_sdReady = false;
    if (g_sdOnMmc) SD_MMC.end(); else SD.end();
    g_sdOnMmc = false;
    g_lastSdProbeMs = millis();
}

static void resetWavStreamState(WavStreamState& wav) {
    if (wav.file) {
        wav.file.close();
    }
    wav.active = false;
    wav.dataBytesRemaining = 0;
    wav.sampleRate = AUDIO_SAMPLE_RATE;
    wav.channels = 1;
    wav.volumePercent = 100;
    wav.isSdStream = false;
    wav.source = AudioTestSource::None;
}

static bool ensureFlashFsMounted() {
    if (g_flashFsReady) {
        return true;
    }

    if (!SPIFFS.begin(false)) {
        // Не форматируем сами: сбой чтения стёр бы встроенные звуки. Раздел заливается образом FS.
        Console.print("\n[AUDIO][ERR] SPIFFS не монтируется — встроенные звуки недоступны (залейте образ FS)");
        return false;
    }

    g_flashFsReady = true;
    return true;
}

static bool ensureSdMounted(bool forceProbe = false) {
    if (g_sdReady) {
        if (sdCardType() == CARD_NONE) {
            invalidateSdMount("card removed");
            return false;
        }
        return true;
    }

    if (!forceProbe && g_lastSdProbeMs != 0) {
        const uint32_t elapsed = millis() - g_lastSdProbeMs;
        if (elapsed < SD_REPROBE_INTERVAL_MS) {
            return false;
        }
    }

    g_lastSdProbeMs = millis();

    if (mountSdMmc()) {
        g_sdOnMmc = true;
        g_sdReady = true;
        Console.print("\n[SD] Карта подключена: SDMMC, 1 бит");
        return true;
    }

#if LED_STRIP_PIN == SD_SPI_CS_PIN
    // CS карты не подключён, нога отдана ленте подсветки: только SDMMC, запасного SPI нет
    return false;
#endif
    g_sdSpi.begin(SD_SPI_SCK_PIN, SD_SPI_MISO_PIN, SD_SPI_MOSI_PIN, SD_SPI_CS_PIN);
    // 44,1 кГц стерео — 176 КБ/с с карты: берём 8 МГц (20 МГц на проводах макета давали сбои записи), при сбое — 4 МГц
    if (!SD.begin(SD_SPI_CS_PIN, g_sdSpi, 8000000)) {
        SD.end();
        if (!SD.begin(SD_SPI_CS_PIN, g_sdSpi, 4000000)) {
            SD.end();
            return false;
        }
        Console.print("\n[SD] Карта на 4 МГц (8 МГц не прошли)");
    }

    if (SD.cardType() == CARD_NONE) {
        invalidateSdMount("card detect failed after mount");
        return false;
    }

    Console.print("\n[SD] Карта подключена: SPI (SDMMC не ответил)");
    g_sdReady = true;
    return true;
}

static bool initI2S() {
    if (g_i2sReady) {
        return true;
    }

    i2s_config_t config = {};
    config.mode = static_cast<i2s_mode_t>(I2S_MODE_MASTER | I2S_MODE_TX);
    config.sample_rate = AUDIO_SAMPLE_RATE;
    config.bits_per_sample = I2S_BITS_PER_SAMPLE_16BIT;
    config.channel_format = I2S_CHANNEL_FMT_RIGHT_LEFT;
    // Keep classic I2S frame format without using deprecated symbol aliases.
    config.communication_format = static_cast<i2s_comm_format_t>(0x01);
    config.intr_alloc_flags = ESP_INTR_FLAG_LEVEL1;
    config.dma_buf_count = 32;   // запас ~186 мс на 44,1 кГц: паузы карты и записи флеша не слышны
    config.dma_buf_len = 256;
    config.use_apll = false;
    config.tx_desc_auto_clear = true;
    config.fixed_mclk = 0;

    i2s_pin_config_t pins = {};
    pins.bck_io_num = AUDIO_I2S_BCLK_PIN;
    pins.ws_io_num = AUDIO_I2S_LRCLK_PIN;
    pins.data_out_num = AUDIO_I2S_DOUT_PIN;
    pins.mck_io_num = I2S_PIN_NO_CHANGE;   // ноль здесь = MCLK на GPIO0 (BOOT)!
    pins.data_in_num = I2S_PIN_NO_CHANGE;

    esp_err_t err = i2s_driver_install(AUDIO_I2S_PORT, &config, 64, &g_i2sEvtQueue);
    if (err != ESP_OK) {
        Console.printf("\n[AUDIO][ERR] I2S install failed: %d", static_cast<int>(err));
        return false;
    }

    err = i2s_set_pin(AUDIO_I2S_PORT, &pins);
    if (err != ESP_OK) {
        Console.printf("\n[AUDIO][ERR] I2S pin config failed: %d", static_cast<int>(err));
        i2s_driver_uninstall(AUDIO_I2S_PORT);
        return false;
    }

    g_i2sReady = true;
    Console.printf("\n[AUDIO] I2S шина готова");
    return true;
}

static bool setI2SRate(uint32_t sampleRate) {
    if (!g_i2sReady) {
        return false;
    }

    esp_err_t err = i2s_set_clk(
        AUDIO_I2S_PORT,
        sampleRate,
        I2S_BITS_PER_SAMPLE_16BIT,
        I2S_CHANNEL_STEREO
    );

    if (err != ESP_OK) {
        Console.printf("\n[AUDIO][ERR] I2S set_clk failed: %d", static_cast<int>(err));
        return false;
    }

    return true;
}

static constexpr uint32_t kI2sIdleOffMs = 2000;   // тишина дольше — шина I2S выключается

static void stopI2S() {
    if (!g_i2sReady) {
        return;
    }

    i2s_zero_dma_buffer(AUDIO_I2S_PORT);
    i2s_driver_uninstall(AUDIO_I2S_PORT);
    g_i2sReady = false;
    // Линии держим в нуле: без тактов MAX98357A уходит в отключение и молчит,
    // а «висящие» входы ловили бы наводки.
    const uint8_t pins[] = {AUDIO_I2S_BCLK_PIN, AUDIO_I2S_LRCLK_PIN, AUDIO_I2S_DOUT_PIN};
    for (uint8_t pin : pins) {
        pinMode(pin, OUTPUT);
        digitalWrite(pin, LOW);
    }
}

static bool openWavStreamFromFs(fs::FS& fs, const char* path, WavStreamState& outStream) {
    if (!path || path[0] == '\0') {
        return false;
    }

    File f = fs.open(path, FILE_READ);
    if (!f) {
        Console.printf("\n[AUDIO] WAV open failed: %s", path);
        return false;
    }

    const size_t fileSize = static_cast<size_t>(f.size());
    if (fileSize < 44) {
        f.close();
        Console.printf("\n[AUDIO] WAV too small: %s (%lu bytes)", path, static_cast<unsigned long>(fileSize));
        return false;
    }

    // RIFF/WAVE разбираем по блокам: между fmt и data бывают LIST/INFO (теги из редакторов),
    // fact, bext и т. п. — пропускаем их, а не считаем заголовок фиксированным 44-байтным.
    auto rd16 = [](const uint8_t* p) -> uint16_t {
        return static_cast<uint16_t>(p[0] | (p[1] << 8));
    };
    auto rd32 = [](const uint8_t* p) -> uint32_t {
        return static_cast<uint32_t>(p[0]) |
               (static_cast<uint32_t>(p[1]) << 8) |
               (static_cast<uint32_t>(p[2]) << 16) |
               (static_cast<uint32_t>(p[3]) << 24);
    };

    uint8_t riff[12] = {0};
    if (f.read(riff, sizeof(riff)) != sizeof(riff) ||
        std::memcmp(riff, "RIFF", 4) != 0 || std::memcmp(riff + 8, "WAVE", 4) != 0) {
        f.close();
        Console.printf("\n[AUDIO] WAV header unsupported/corrupted: %s", path);
        return false;
    }

    bool haveFmt = false;
    uint16_t audioFormat = 0, channels = 0, bits = 0;
    uint32_t sampleRate = 0, dataSize = 0, dataOffset = 0;
    size_t pos = 12;
    for (int guard = 0; guard < 32 && pos + 8 <= fileSize; ++guard) {
        uint8_t ch[8];
        if (!f.seek(pos, SeekSet) || f.read(ch, 8) != 8) break;
        const uint32_t size = rd32(ch + 4);
        if (std::memcmp(ch, "fmt ", 4) == 0 && size >= 16) {
            uint8_t fmt[16];
            if (f.read(fmt, 16) != 16) break;
            audioFormat = rd16(fmt + 0);
            channels = rd16(fmt + 2);
            sampleRate = rd32(fmt + 4);
            bits = rd16(fmt + 14);
            if (audioFormat == 0xFFFE && size >= 40) {   // WAVE_FORMAT_EXTENSIBLE: подформат PCM
                uint8_t ext[24];
                if (f.read(ext, 24) == 24) audioFormat = rd16(ext + 8);
            }
            haveFmt = true;
        } else if (std::memcmp(ch, "data", 4) == 0) {
            dataOffset = static_cast<uint32_t>(pos + 8);
            dataSize = size;
            if (dataOffset + dataSize > fileSize) {   // обрезанный файл: играем, сколько есть
                dataSize = static_cast<uint32_t>(fileSize - dataOffset);
            }
            break;
        }
        pos += 8 + size + (size & 1);
    }

    if (!haveFmt || dataOffset == 0) {
        f.close();
        Console.printf("\n[AUDIO] WAV header unsupported/corrupted: %s", path);
        return false;
    }

    dataSize &= ~1U;
    if (audioFormat != 1 || (channels != 1 && channels != 2) || bits != 16 || dataSize == 0) {
        f.close();
        Console.printf("\n[AUDIO] WAV format must be PCM16 mono/stereo: %s (fmt=%u, ch=%u, bits=%u)",
                       path, audioFormat, channels, bits);
        return false;
    }

    if (!f.seek(dataOffset, SeekSet)) {
        f.close();
        Console.printf("\n[AUDIO][WARN] WAV seek to data failed: %s", path);
        return false;
    }

    outStream.file = f;
    outStream.channels = static_cast<uint8_t>(channels);
    outStream.sampleRate = sampleRate;
    outStream.dataBytesRemaining = dataSize;
    outStream.dataBytesTotal = dataSize;
    outStream.active = (dataSize > 0);
    return true;
}

static bool pathHasWavExtension(const char* name) {
    if (!name) return false;
    const char* dot = strrchr(name, '.');
    if (!dot) return false;
    return (tolower(static_cast<unsigned char>(dot[1])) == 'w' &&
            tolower(static_cast<unsigned char>(dot[2])) == 'a' &&
            tolower(static_cast<unsigned char>(dot[3])) == 'v' &&
            dot[4] == '\0');
}

static bool findSdTestWav(char* outPath, size_t outPathSize) {
    if (!ensureSdMounted()) {
        return false;
    }

    static const char* kAudioDirs[] = {"/alarms", "/Alarms", "/bells", "/Bells"};
    for (size_t d = 0; d < (sizeof(kAudioDirs) / sizeof(kAudioDirs[0])); ++d) {
        File folder = audioSdFs().open(kAudioDirs[d]);
        if (!folder || !folder.isDirectory()) {
            continue;
        }

        File f = folder.openNextFile();
        while (f) {
            if (!f.isDirectory() && pathHasWavExtension(f.name())) {
                // f.name() — только имя файла (без каталога): собираем полный путь
                snprintf(outPath, outPathSize, "%s/%s", kAudioDirs[d], f.name());
                f.close();
                folder.close();
                return true;
            }
            f.close();
            f = folder.openNextFile();
        }

        folder.close();
    }

    return false;
}

// Файл с номером в каталоге: <любой префикс>N[__что угодно].wav, например system_2__Song.wav
static bool findSdWavByNumber(const char* dir, uint8_t number, char* outPath, size_t outPathSize) {
    File folder = audioSdFs().open(dir);
    if (!folder || !folder.isDirectory()) return false;
    File f = folder.openNextFile();
    while (f) {
        const char* name = f.isDirectory() ? nullptr : f.name();
        if (name && pathHasWavExtension(name)) {
            const char* p = name;
            while (*p && !isdigit(static_cast<unsigned char>(*p))) ++p;
            if (*p && atoi(p) == number) {
                snprintf(outPath, outPathSize, "%s/%s", dir, name);
                f.close();
                folder.close();
                return true;
            }
        }
        f.close();
        f = folder.openNextFile();
    }
    folder.close();
    return false;
}

static bool findSdAlarmWavByMelody(uint8_t melodyNumber, char* outPath, size_t outPathSize) {
    if (!outPath || outPathSize == 0) return false;
    if (!ensureSdMounted()) return false;

    // Приоритетные имена в каталогах /alarms и /Alarms:
    // alarm_<N>.wav, alarm<N>.wav, <N>.wav
    static const char* kAlarmDirs[] = {"/alarms", "/Alarms"};
    char candidates[6][48] = {{0}};
    size_t candidateCount = 0;

    for (size_t d = 0; d < (sizeof(kAlarmDirs) / sizeof(kAlarmDirs[0])); ++d) {
        const char* dir = kAlarmDirs[d];
        snprintf(candidates[candidateCount++], sizeof(candidates[0]), "%s/alarm_%u.wav", dir, static_cast<unsigned>(melodyNumber));
        snprintf(candidates[candidateCount++], sizeof(candidates[0]), "%s/alarm%u.wav", dir, static_cast<unsigned>(melodyNumber));
        snprintf(candidates[candidateCount++], sizeof(candidates[0]), "%s/%u.wav", dir, static_cast<unsigned>(melodyNumber));
    }

    for (size_t i = 0; i < candidateCount; ++i) {
        if (audioSdFs().exists(candidates[i])) {
            strlcpy(outPath, candidates[i], outPathSize);
            return true;
        }
    }

    for (size_t d = 0; d < (sizeof(kAlarmDirs) / sizeof(kAlarmDirs[0])); ++d) {
        const char* dir = kAlarmDirs[d];
        File folder = audioSdFs().open(dir);
        if (!folder || !folder.isDirectory()) {
            continue;
        }

        File f = folder.openNextFile();
        while (f) {
            if (!f.isDirectory()) {
                const char* name = f.name();
                if (name && pathHasWavExtension(name)) {
                    // Допускаем форматы: alarm_3.wav / alarm3.wav / 3.wav
                    int parsed = -1;
                    if (sscanf(name, "%*[^0-9]%d.wav", &parsed) == 1 ||
                        sscanf(name, "%d.wav", &parsed) == 1) {
                        if (parsed == static_cast<int>(melodyNumber)) {
                            // name — без каталога: полный путь /alarms/<имя>
                            snprintf(outPath, outPathSize, "%s/%s", dir, name);
                            f.close();
                            folder.close();
                            return true;
                        }
                    }
                }
            }
            f.close();
            f = folder.openNextFile();
        }

        folder.close();
    }

    return false;
}

static bool resolveSdChimePath(const char* fileName, char* outPath, size_t outPathSize) {
    if (!fileName || fileName[0] == '\0' || !outPath || outPathSize == 0) {
        return false;
    }
    if (!ensureSdMounted()) {
        return false;
    }

    static const char* kChimeDirs[] = {"/bells", "/Bells"};
    char candidate[64] = {0};

    for (size_t i = 0; i < (sizeof(kChimeDirs) / sizeof(kChimeDirs[0])); ++i) {
        const char* dir = kChimeDirs[i];
        snprintf(candidate, sizeof(candidate), "%s/%s", dir, fileName);

        if (audioSdFs().exists(candidate)) {
            strlcpy(outPath, candidate, outPathSize);
            return true;
        }
    }

    return false;
}

// Файл боя по префиксу и номеру в /bells: hour_3__Big_Ben.wav, quarter_3.wav, noon_1__Melody.wav
static bool findSdBellWav(const char* prefix, uint8_t number, char* outPath, size_t outPathSize) {
    if (!prefix || number == 0 || !outPath || outPathSize == 0) return false;
    if (!ensureSdMounted()) return false;
    const size_t preLen = strlen(prefix);
    static const char* kChimeDirs[] = {"/bells", "/Bells"};
    for (const char* dir : kChimeDirs) {
        File folder = audioSdFs().open(dir);
        if (!folder || !folder.isDirectory()) continue;
        File f = folder.openNextFile();
        while (f) {
            const char* name = f.isDirectory() ? nullptr : f.name();
            if (name && pathHasWavExtension(name) && strncasecmp(name, prefix, preLen) == 0 &&
                isdigit(static_cast<unsigned char>(name[preLen])) && atoi(name + preLen) == number) {
                snprintf(outPath, outPathSize, "%s/%s", dir, name);
                f.close();
                folder.close();
                return true;
            }
            f.close();
            f = folder.openNextFile();
        }
        folder.close();
    }
    return false;
}

static const char* selectFlashTestFile() {
    if (SPIFFS.exists(FLASH_ALARM_WAV)) {
        return FLASH_ALARM_WAV;
    }
    return nullptr;
}

static void logFlashAudioInventory() {
    struct AssetSpec {
        const char* path;
        bool required;
    };

    static const AssetSpec kFlashAssets[] = {
        { FLASH_ALARM_WAV, true },
        { FLASH_CHIMES_WAV, true },
        { SFX_OK, true },
        { SFX_ERROR, true },
        { FLASH_STARTUP_GREETING_WAV, false }
    };

    size_t foundCount = 0;
    size_t requiredMissingCount = 0;
    size_t optionalMissingCount = 0;

    for (size_t i = 0; i < (sizeof(kFlashAssets) / sizeof(kFlashAssets[0])); ++i) {
        if (SPIFFS.exists(kFlashAssets[i].path)) {
            foundCount += 1;
            continue;
        }

        if (kFlashAssets[i].required) {
            requiredMissingCount += 1;
            Console.printf("\n[AUDIO][FLASH][MISSING][REQ] %s", kFlashAssets[i].path);
        } else {
            optionalMissingCount += 1;
            Console.printf("\n[AUDIO][FLASH][MISSING][OPT] %s", kFlashAssets[i].path);
        }
    }

    Console.printf("\n[AUDIO][FLASH] WAV inventory: found %u/%u, missing required=%u, optional=%u",
                  static_cast<unsigned>(foundCount),
                  static_cast<unsigned>(sizeof(kFlashAssets) / sizeof(kFlashAssets[0])),
                  static_cast<unsigned>(requiredMissingCount),
                  static_cast<unsigned>(optionalMissingCount));
}

static void probeAudioSourcesOnStartup() {
    constexpr bool kProbeSdOnStartup = false;
    if (kProbeSdOnStartup) {
        const bool sdMounted = ensureSdMounted(true);
        Console.print(sdMounted ? "\n[AUDIO] microSD найдена" : "\n[AUDIO] microSD не найдена");
    } else {
        Console.print("\n[AUDIO] microSD startup-probe пропущен");
    }

    const bool flashReady = ensureFlashFsMounted();
    if (!flashReady) {
        Console.print("\n[AUDIO][FLASH][ERR] недоступна (SPIFFS mount failed)");
        return;
    }

    const char* selectedFlashFile = flashReady ? selectFlashTestFile() : nullptr;
    if (selectedFlashFile != nullptr) {
        Console.printf("\n[AUDIO] Внутренний WAV найден: %s", selectedFlashFile);
    } else {
        Console.print("\n[AUDIO][WARN] Внутренний WAV-файл не найден, доступен тональный сигнал");
    }

    logFlashAudioInventory();
}

static uint8_t clampVolumePercent(uint8_t v) {
    return (v > 100U) ? 100U : v;
}

static uint8_t resolveVolumePercent(const AudioCommand& cmd) {
    switch (cmd.volumeProfile) {
        case AudioVolumeProfile::Notification:
            return clampVolumePercent(config.notification_volume);
        case AudioVolumeProfile::Alarm:
            return clampVolumePercent(config.alarm_volume);
        case AudioVolumeProfile::Alarm2:
            return clampVolumePercent(config.alarm2_volume);
        case AudioVolumeProfile::Chime:
            return clampVolumePercent(config.chime_volume);
        case AudioVolumeProfile::Fixed:
        default:
            return clampVolumePercent(cmd.fixedVolumePercent);
    }
}

// Нарастание громкости будильника: за kAlarmRampMs от kAlarmRampFromDb до уставки этого будильника.
// Закон логарифмический (равные прибавки в дБ за равное время) — на слух громкость растёт равномерно.
// Верх — всегда текущая уставка громкости будильника (50% так 50%), кривая одна и та же в долях.
// Повторы мелодии внутри звонка идут уже на полной уставке.
static constexpr uint32_t kAlarmRampMs = 15000;
static constexpr float kAlarmRampFromDb = -40.0f;   // старт: 1% амплитуды от уставки, почти тишина
static volatile bool g_alarmRampOn = false;
// Диагностика щелчков: опустошения DMA (DMA отыграл всё, а новых данных нет — вставлена тишина),
// самое долгое чтение куска с карты, короткие чтения (не кратные кадру — сдвиг каналов)
static volatile uint32_t g_underruns = 0;
static volatile uint32_t g_readMaxUs = 0;
static volatile uint32_t g_shortReads = 0;
static volatile uint32_t g_txDone = 0;        // отыгранных буферов DMA (проверка, что события идут)
static uint32_t g_toneStartMs = 0;
static constexpr uint32_t kToneRate = 44100;
static volatile uint32_t g_alarmRampStartMs = 0;

// Множитель нарастания, 0..32768 (32768 = уставка)
static int32_t alarmRampGainQ15(AudioVolumeProfile profile) {
    if (!g_alarmRampOn || (profile != AudioVolumeProfile::Alarm && profile != AudioVolumeProfile::Alarm2)) return 32768;
    const uint32_t e = millis() - g_alarmRampStartMs;
    if (e >= kAlarmRampMs) return 32768;
    const float db = kAlarmRampFromDb * (1.0f - static_cast<float>(e) / kAlarmRampMs);
    return static_cast<int32_t>(32768.0f * powf(10.0f, db / 20.0f));
}

static void applyVolumeToInterleavedBuffer(int16_t* samples, size_t sampleCount, uint8_t volumePercent,
                                           int32_t gainQ15 = 32768) {
    if (!samples || sampleCount == 0) {
        return;
    }

    // Потолок громкости: 100% в настройках = kMaxOutputPercent от полной шкалы.
    // Был срезан до 75% при поиске хрипа; хрип оказался в файлах (лимитер при перекодировке).
    static constexpr int32_t kMaxOutputPercent = 100;
    const int32_t vol = clampVolumePercent(volumePercent);

    // Общий множитель в Q15: громкость (%) x потолок (%) x нарастание
    const int32_t k = static_cast<int32_t>((static_cast<int64_t>(vol) * kMaxOutputPercent * gainQ15) / 10000);
    for (size_t i = 0; i < sampleCount; ++i) {
        samples[i] = static_cast<int16_t>((static_cast<int32_t>(samples[i]) * k) >> 15);
    }
}

// Файл приветствия на карте по настройке: 1..99 — /system/system_N, 101..199 — мелодия будильника N-100
static bool resolveGreetingSdPath(char* out, size_t outSize) {
    const uint8_t g = config.startup_melody;
    if (g >= 1 && g <= 99) return findSdWavByNumber("/system", g, out, outSize);
    if (g >= 101 && g <= 199) return findSdWavByNumber("/alarms", static_cast<uint8_t>(g - 100), out, outSize);
    return false;
}

static void playStartupGreetingIfAvailable(ToneState& tone, WavStreamState& wav) {
    if (!platformGetCapabilities().sound_enabled || config.vacation) {   // режим отпуска: без приветствия
        return;
    }

    AudioCommand cmd = {
        AudioCommandType::PlayFlashFile,
        AudioVolumeProfile::Notification,
        100,
        0,
        0,
        0,
        {0}
    };

    // Выбранный звук: системный /system/system_N или мелодия будильника; нет файла — стандартное
    char numbered[96] = {0};
    if (ensureSdMounted(true) && resolveGreetingSdPath(numbered, sizeof(numbered))) {
        cmd.type = AudioCommandType::PlaySdFile;
        strlcpy(cmd.path, numbered, sizeof(cmd.path));
        applyCommand(cmd, tone, wav);
        return;
    }

    if (ensureSdMounted(true) && audioSdFs().exists(SD_STARTUP_GREETING_WAV)) {
        cmd.type = AudioCommandType::PlaySdFile;
        strlcpy(cmd.path, SD_STARTUP_GREETING_WAV, sizeof(cmd.path));
        applyCommand(cmd, tone, wav);
        return;
    }

    if (ensureFlashFsMounted() && SPIFFS.exists(FLASH_STARTUP_GREETING_WAV)) {
        cmd.type = AudioCommandType::PlayFlashFile;
        strlcpy(cmd.path, FLASH_STARTUP_GREETING_WAV, sizeof(cmd.path));
        applyCommand(cmd, tone, wav);
    }
}

static const char* sourceName(AudioTestSource source) {
    switch (source) {
        case AudioTestSource::FlashWav: return "Flash FS: internal WAV";
        case AudioTestSource::Tone: return "Generated tone";
        default: return "none";
    }
}

static const char* startStatusNameInternal(AudioStartStatus status) {
    switch (status) {
        case AudioStartStatus::Queued: return "queued";
        case AudioStartStatus::ErrorQueueUnavailable: return "queue unavailable";
        case AudioStartStatus::ErrorFlashFsUnavailable: return "Flash FS unavailable";
        case AudioStartStatus::ErrorFlashFileNotFound: return "Flash file not found";
        case AudioStartStatus::ErrorSdCardUnavailable: return "microSD unavailable";
        case AudioStartStatus::ErrorSdAudioNotFound: return "microSD audio not found";
        default: return "unknown";
    }
}

static const char* sfxPath(AudioSfxId id) {
    switch (id) {
        // звуки BLE убраны вместе с BLE (1,5 МБ внутренней памяти)
        case AudioSfxId::BleEnabled:
        case AudioSfxId::BleDisabled:
        case AudioSfxId::BleConnected:
        case AudioSfxId::BleDisconnected: return nullptr;
        case AudioSfxId::OperationOk: return SFX_OK;
        case AudioSfxId::OperationError: return SFX_ERROR;
        default: return nullptr;
    }
}

static void sfxToneFallback(AudioSfxId id, uint16_t& freq, uint16_t& duration) {
    switch (id) {
        case AudioSfxId::BleEnabled:      freq = 1000; duration = 120; break;
        case AudioSfxId::BleDisabled:     freq = 600;  duration = 120; break;
        case AudioSfxId::BleConnected:    freq = 1400; duration = 100; break;
        case AudioSfxId::BleDisconnected: freq = 500;  duration = 140; break;
        case AudioSfxId::OperationOk:     freq = 1200; duration = 90;  break;
        case AudioSfxId::OperationError:  freq = 350;  duration = 180; break;
        default:                          freq = 880;  duration = 120; break;
    }
}

static void applyCommand(const AudioCommand& cmd, ToneState& tone, WavStreamState& wav) {
    if ((cmd.type == AudioCommandType::PlayFlashFile || cmd.type == AudioCommandType::PlaySdFile || cmd.type == AudioCommandType::PlayTestTone || cmd.type == AudioCommandType::PlaySfx) && !g_i2sReady) {
        if (!initI2S()) {
            Console.print("\n[AUDIO] I2S not ready, play command ignored");
            return;
        }
    }

    switch (cmd.type) {
        case AudioCommandType::PlayFlashFile: {
            tone.active = false;
            resetWavStreamState(wav);
            const uint8_t volumePercent = resolveVolumePercent(cmd);

            if (ensureFlashFsMounted() && openWavStreamFromFs(SPIFFS, cmd.path, wav)) {
                wav.isSdStream = false;
                wav.volumePercent = volumePercent;
                wav.profile = cmd.volumeProfile;
                if (setI2SRate(wav.sampleRate)) {
                    wav.source = AudioTestSource::FlashWav;
                    g_lastTestSource = AudioTestSource::FlashWav;
                    g_audioPlaybackActive = wav.active;
                    Console.printf("\n[AUDIO][TEST] source: Flash FS: %s", cmd.path);
                } else {
                    resetWavStreamState(wav);
                    Console.print("\n[AUDIO] Unable to set I2S sample rate for fallback source");
                }
            } else {
                Console.printf("\n[AUDIO][ERR] не удалось прочитать файл из Flash FS: %s (подробности выше)", cmd.path);
            }
            break;
        }
        case AudioCommandType::PlaySdFile: {
            tone.active = false;
            resetWavStreamState(wav);
            const uint8_t volumePercent = resolveVolumePercent(cmd);

            if (ensureSdMounted() && openWavStreamFromFs(audioSdFs(), cmd.path, wav)) {
                wav.isSdStream = true;
                wav.volumePercent = volumePercent;
                wav.profile = cmd.volumeProfile;
                if (setI2SRate(wav.sampleRate)) {
                    wav.source = AudioTestSource::FlashWav;
                    g_lastTestSource = AudioTestSource::FlashWav;
                    g_audioPlaybackActive = wav.active;
                    Console.printf("\n[AUDIO][TEST] source: microSD: %s", cmd.path);
                } else {
                    resetWavStreamState(wav);
                    Console.print("\n[AUDIO][ERR] не удалось выставить I2S частоту для microSD файла");
                }
            } else {
                Console.printf("\n[AUDIO][WARN] не удалось прочитать WAV с microSD: %s (подробности выше)", cmd.path);
            }
            break;
        }
        case AudioCommandType::PlayTestTone: {
            resetWavStreamState(wav);
            const uint16_t freq = cmd.freqHz;   // 0 — тишина при работающей шине (проверка щелчков)
            const uint16_t duration = (cmd.durationMs == 0) ? 1000 : cmd.durationMs;
            const uint8_t volumePercent = resolveVolumePercent(cmd);

            tone.freqHz = freq;
            tone.remainingSamples = (kToneRate * duration) / 1000UL;
            tone.phase = 0;
            tone.volumePercent = volumePercent;
            tone.active = (tone.remainingSamples > 0);
            g_lastTestSource = AudioTestSource::Tone;
            g_audioPlaybackActive = tone.active;
            (void)setI2SRate(kToneRate);
            g_toneStartMs = millis();

            Console.printf("\n[AUDIO] play test tone: %u Hz, %u ms", freq, duration);
            break;
        }
        case AudioCommandType::PlaySfx: {
            tone.active = false;
            resetWavStreamState(wav);

            const AudioSfxId sfx = static_cast<AudioSfxId>(cmd.sfxId);
            const char* path = sfxPath(sfx);
            const uint8_t volumePercent = resolveVolumePercent(cmd);

            if (path && ensureFlashFsMounted() && openWavStreamFromFs(SPIFFS, path, wav) && setI2SRate(wav.sampleRate)) {
                wav.isSdStream = false;
                wav.volumePercent = volumePercent;
                wav.profile = cmd.volumeProfile;
                wav.source = AudioTestSource::FlashWav;
                g_audioPlaybackActive = wav.active;
                Console.printf("\n[AUDIO][SFX] source: Flash FS: %s", path);
            } else {
                resetWavStreamState(wav);
                uint16_t f = 880;
                uint16_t d = 120;
                sfxToneFallback(sfx, f, d);
                const AudioCommand toneCmd = {
                    AudioCommandType::PlayTestTone,
                    cmd.volumeProfile,
                    cmd.fixedVolumePercent,
                    f,
                    d,
                    0,
                    {0}
                };
                applyCommand(toneCmd, tone, wav);
            }
            break;
        }
        case AudioCommandType::Stop:
            tone.active = false;
            tone.remainingSamples = 0;
            tone.phase = 0;
            resetWavStreamState(wav);
            g_audioPlaybackActive = false;
            if (g_i2sReady) {
                i2s_zero_dma_buffer(AUDIO_I2S_PORT);
            }
            Console.print("\n[AUDIO] stop playback");
            break;
    }
}

static void drainI2sEvents(bool count) {
    if (!g_i2sEvtQueue) return;
    i2s_event_t ev;
    while (xQueueReceive(g_i2sEvtQueue, &ev, 0) == pdTRUE) {
        if (ev.type == I2S_EVENT_TX_DONE) ++g_txDone;
        if (ev.type == I2S_EVENT_TX_Q_OVF && count) ++g_underruns;
    }
}

// Проверочный тон: синус (или тишина при 0 Гц) 44,1 кГц, запись в I2S целиком, без пропусков —
// чтобы по нему отличать щелчки в данных от наводок и питания
static void feedToneChunk(ToneState& tone) {
    if (!tone.active || tone.remainingSamples == 0 || !g_i2sReady) {
        return;
    }

    static int16_t interleaved[AUDIO_CHUNK_SAMPLES * 2];
    const uint32_t phaseStep = static_cast<uint32_t>((static_cast<uint64_t>(tone.freqHz) << 32) / kToneRate);

    uint16_t count = AUDIO_CHUNK_SAMPLES;
    if (tone.remainingSamples < count) {
        count = static_cast<uint16_t>(tone.remainingSamples);
    }

    for (uint16_t i = 0; i < count; ++i) {
        const int16_t sample = tone.freqHz
            ? static_cast<int16_t>(29000.0f * sinf(static_cast<float>(tone.phase) * (6.2831853f / 4294967296.0f)))
            : 0;
        tone.phase += phaseStep;
        interleaved[2 * i] = sample;      // L
        interleaved[2 * i + 1] = sample;  // R
    }

    applyVolumeToInterleavedBuffer(interleaved, static_cast<size_t>(count) * 2U, tone.volumePercent);
    drainI2sEvents(millis() - g_toneStartMs > 300);

    const size_t bytesToWrite = static_cast<size_t>(count) * sizeof(int16_t) * 2;
    size_t total = 0;
    const uint8_t* out = reinterpret_cast<const uint8_t*>(interleaved);
    const uint32_t deadline = millis() + 200;
    while (total < bytesToWrite && millis() < deadline) {
        size_t w = 0;
        i2s_write(AUDIO_I2S_PORT, out + total, bytesToWrite - total, &w, pdMS_TO_TICKS(20));
        total += w;
    }

    if (count >= tone.remainingSamples) {
        tone.remainingSamples = 0;
    } else {
        tone.remainingSamples -= count;
    }

    if (tone.remainingSamples == 0) {
        tone.active = false;
        g_audioPlaybackActive = false;
        Console.print("\n[AUDIO] Playback finished");
    }
}

static void feedWavStreamChunk(WavStreamState& wav) {
    if (!wav.active || !wav.file || wav.dataBytesRemaining == 0 || !g_i2sReady) {
        return;
    }

    static int16_t interleaved[AUDIO_CHUNK_SAMPLES * 2];
    static int16_t monoBuffer[AUDIO_CHUNK_SAMPLES];

    uint16_t frames = AUDIO_CHUNK_SAMPLES;
    const size_t frameBytes = static_cast<size_t>(wav.channels) * sizeof(int16_t);
    const size_t remainingFrames = wav.dataBytesRemaining / frameBytes;
    if (remainingFrames < frames) {
        frames = static_cast<uint16_t>(remainingFrames);
    }

    if (frames == 0) {
        wav.active = false;
        g_audioPlaybackActive = false;
        resetWavStreamState(wav);
        Console.print("\n[AUDIO] Playback finished");
        return;
    }

    size_t payloadBytes = 0;

    if (wav.channels == 1) {
        payloadBytes = static_cast<size_t>(frames) * sizeof(int16_t);
        const size_t readBytes = wav.file.read(reinterpret_cast<uint8_t*>(monoBuffer), payloadBytes);
        if (readBytes == 0) {
            if (wav.isSdStream) {
                invalidateSdMount("read error while streaming (mono)");
            }
            wav.active = false;
            g_audioPlaybackActive = false;
            resetWavStreamState(wav);
            Console.print("\n[AUDIO] WAV stream read reached EOF unexpectedly");
            Console.print("\n[AUDIO] Playback finished");
            return;
        }

        const uint16_t framesRead = static_cast<uint16_t>(readBytes / sizeof(int16_t));
        for (uint16_t i = 0; i < framesRead; ++i) {
            const int16_t s = monoBuffer[i];
            interleaved[2 * i] = s;
            interleaved[2 * i + 1] = s;
        }
        frames = framesRead;
        payloadBytes = static_cast<size_t>(frames) * sizeof(int16_t);
    } else {
        payloadBytes = static_cast<size_t>(frames) * 2 * sizeof(int16_t);
        const uint32_t r0 = micros();
        const size_t readBytes = wav.file.read(reinterpret_cast<uint8_t*>(interleaved), payloadBytes);
        const uint32_t rUs = micros() - r0;
        if (rUs > g_readMaxUs) g_readMaxUs = rUs;
        if (readBytes != payloadBytes) ++g_shortReads;
        if (readBytes == 0) {
            if (wav.isSdStream) {
                invalidateSdMount("read error while streaming (stereo)");
            }
            wav.active = false;
            g_audioPlaybackActive = false;
            resetWavStreamState(wav);
            Console.print("\n[AUDIO] WAV stream read reached EOF unexpectedly");
            Console.print("\n[AUDIO] Playback finished");
            return;
        }
        frames = static_cast<uint16_t>(readBytes / (2 * sizeof(int16_t)));
        payloadBytes = static_cast<size_t>(frames) * 2 * sizeof(int16_t);
    }

    if (frames == 0) {
        wav.active = false;
        g_audioPlaybackActive = false;
        resetWavStreamState(wav);
        Console.print("\n[AUDIO] Playback finished");
        return;
    }

    // Громкость читаем на каждом куске: ползунок в вебе меняет звук сразу, без перезапуска
    uint8_t vol = wav.volumePercent;
    if (wav.profile != AudioVolumeProfile::Fixed) {
        AudioCommand live = {};
        live.volumeProfile = wav.profile;
        vol = resolveVolumePercent(live);
    }
    applyVolumeToInterleavedBuffer(interleaved, static_cast<size_t>(frames) * 2U, vol, alarmRampGainQ15(wav.profile));

    drainI2sEvents(wav.dataBytesRemaining + 65536 < wav.dataBytesTotal);   // начало файла не в счёт

    const size_t bytesToWrite = static_cast<size_t>(frames) * 2 * sizeof(int16_t);
    size_t totalWritten = 0;
    const uint8_t* outPtr = reinterpret_cast<const uint8_t*>(interleaved);
    const unsigned long writeDeadline = millis() + 40UL;

    while (totalWritten < bytesToWrite) {
        size_t chunkWritten = 0;
        i2s_write(AUDIO_I2S_PORT,
                  outPtr + totalWritten,
                  bytesToWrite - totalWritten,
                  &chunkWritten,
                  pdMS_TO_TICKS(5));

        totalWritten += chunkWritten;

        if (chunkWritten == 0) {
            if (millis() >= writeDeadline) {
                break;
            }
            vTaskDelay(pdMS_TO_TICKS(1));
        }
    }

    // ВАЖНО: из файла уже считан payloadBytes, поэтому счётчик оставшихся данных
    // должен уменьшаться именно на объём прочитанного файла, а не на bytesWritten в I2S.
    // Иначе при частичных i2s_write возникает ложный "interrupted before data chunk end".
    const size_t consumedBytes = payloadBytes;
    if (consumedBytes >= wav.dataBytesRemaining) {
        wav.dataBytesRemaining = 0;
    } else {
        wav.dataBytesRemaining -= consumedBytes;
    }

    if (totalWritten < bytesToWrite) {
        Console.printf("\n[AUDIO] WARN: I2S partial write %lu/%lu bytes",
                      static_cast<unsigned long>(totalWritten),
                      static_cast<unsigned long>(bytesToWrite));
    }

    if (wav.dataBytesRemaining == 0) {
        wav.active = false;
        g_audioPlaybackActive = false;
        Console.print("\n[AUDIO] Playback finished");
        resetWavStreamState(wav);
        return;
    }

    if (!wav.file.available()) {
        if (wav.isSdStream) {
            invalidateSdMount("stream ended unexpectedly (card removed?)");
        }
        wav.active = false;
        g_audioPlaybackActive = false;
        Console.println("\n[AUDIO] WAV stream interrupted before data chunk end");
        Console.println("\n[AUDIO] Playback finished");
        resetWavStreamState(wav);
    }
}

static void audioTaskEntry(void* /*param*/) {
    g_audioTaskRunning = true;

    const bool i2sReadyNow = initI2S();
    if (i2sReadyNow) {
        Console.print("\n[AUDIO] Инициализировано");
    } else {
        Console.print("\n[AUDIO][ERR] Инициализировано (I2S недоступна, повторная инициализация в фоне)");
    }

    probeAudioSourcesOnStartup();

    ToneState tone;
    WavStreamState wav;
    AudioCommand cmd;

    if (config.startup_melody != 0 && !diagCrashBoot()) {   // после сбоя (может быть ночь) — тихо
        playStartupGreetingIfAvailable(tone, wav);
    }

    for (;;) {
        diagBeat(BEAT_AUDIO);
        while (xQueueReceive(g_audioQueue, &cmd, 0) == pdTRUE) {
            applyCommand(cmd, tone, wav);
        }

        if (!platformGetCapabilities().sound_enabled) {
            tone.active = false;
            resetWavStreamState(wav);
            g_audioPlaybackActive = false;
            vTaskDelay(pdMS_TO_TICKS(150));
            continue;
        }

        if (otaIsBusy()) {
            // Во время OTA аудио — наименьший приоритет.
            tone.active = false;
            resetWavStreamState(wav);
            g_audioPlaybackActive = false;
            if (g_i2sReady) {
                i2s_zero_dma_buffer(AUDIO_I2S_PORT);
            }
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }

        // В тишине шину I2S гасим: постоянные такты дают слышимый писк в динамике.
        // Поднимается снова сама при команде воспроизведения (applyCommand -> initI2S).
        static uint32_t lastSoundMs = 0;
        if (wav.active || tone.active) {
            lastSoundMs = millis();
        } else if (g_i2sReady && millis() - lastSoundMs > kI2sIdleOffMs) {
            stopI2S();
            Console.print("\n[AUDIO] Тишина: шина I2S остановлена");
        }

        if (wav.active) {
            feedWavStreamChunk(wav);
            vTaskDelay(pdMS_TO_TICKS(1));
        } else if (tone.active) {
            feedToneChunk(tone);
            vTaskDelay(pdMS_TO_TICKS(1));
        } else {
            vTaskDelay(pdMS_TO_TICKS(15));
        }
    }
}

} // namespace

void audioTaskStart() {
    if (g_audioTaskHandle != nullptr) {
        return;
    }

    if (!platformGetCapabilities().sound_enabled) {
        Console.print("\n[AUDIO] Подсистема отключена, запуск audioTask пропущен");
        return;
    }

    if (g_audioQueue == nullptr) {
        g_audioQueue = xQueueCreate(8, sizeof(AudioCommand));
        if (g_audioQueue == nullptr) {
            Console.print("\n[AUDIO] ERROR: failed to create command queue");
            return;
        }
    }

    // Core 1: рядом с loop(), приоритет выше веба.
    BaseType_t result = xTaskCreatePinnedToCore(
        audioTaskEntry,
        "audio_task",
        6144,
        nullptr,
        AUDIO_TASK_PRIO,
        &g_audioTaskHandle,
        AUDIO_TASK_CORE
    );

    if (result != pdPASS) {
        g_audioTaskHandle = nullptr;
        g_audioTaskRunning = false;
        Console.print("\n[AUDIO] ERROR: failed to create audioTask");
    }
}

bool audioTaskIsRunning() {
    return g_audioTaskRunning;
}

void audioTaskStop() {
    if (g_audioTaskHandle == nullptr) {
        return;
    }

    vTaskDelete(g_audioTaskHandle);
    g_audioTaskHandle = nullptr;
    g_audioTaskRunning = false;
    stopI2S();

    if (g_audioQueue != nullptr) {
        vQueueDelete(g_audioQueue);
        g_audioQueue = nullptr;
    }

    Console.print("\n[AUDIO] audioTask stopped");
}

bool audioPlayTestTone(uint16_t frequencyHz, uint16_t durationMs, uint8_t volumePercent) {
    if (g_audioQueue == nullptr) {
        return false;
    }

    AudioCommand cmd = {
        AudioCommandType::PlayTestTone,
        AudioVolumeProfile::Fixed,
        volumePercent,
        frequencyHz,
        durationMs,
        0,
        {0}
    };

    return xQueueSend(g_audioQueue, &cmd, 0) == pdTRUE;
}

bool audioPlayTestFallback() {
    return audioPlayFromFlashTest() == AudioStartStatus::Queued;
}

uint32_t audioTxDoneTotal() { return g_txDone; }

void audioDiagTake(uint32_t& underruns, uint32_t& readMaxUs, uint32_t& shortReads) {
    underruns = g_underruns; g_underruns = 0;
    readMaxUs = g_readMaxUs; g_readMaxUs = 0;
    shortReads = g_shortReads; g_shortReads = 0;
}

void audioAlarmRamp(bool on) {
    g_alarmRampStartMs = millis();
    g_alarmRampOn = on;
}

void audioStopPlayback() {
    if (g_audioQueue == nullptr) {
        return;
    }

    AudioCommand cmd = {
        AudioCommandType::Stop,
        AudioVolumeProfile::Fixed,
        100,
        0,
        0,
        0,
        {0}
    };

    (void)xQueueSend(g_audioQueue, &cmd, 0);
}

bool audioPlaySfx(AudioSfxId id) {
    if (g_audioQueue == nullptr) {
        return false;
    }

    AudioCommand cmd = {
        AudioCommandType::PlaySfx,
        AudioVolumeProfile::Notification,
        100,
        0,
        0,
        static_cast<uint8_t>(id),
        {0}
    };

    return xQueueSend(g_audioQueue, &cmd, 0) == pdTRUE;
}

AudioStartStatus audioPlayFromFlashTest() {
    if (g_audioQueue == nullptr) {
        return AudioStartStatus::ErrorQueueUnavailable;
    }
    if (!ensureFlashFsMounted()) {
        return AudioStartStatus::ErrorFlashFsUnavailable;
    }
    const char* selectedFlashFile = selectFlashTestFile();
    if (selectedFlashFile == nullptr) {
        return AudioStartStatus::ErrorFlashFileNotFound;
    }

    AudioCommand cmd = {
        AudioCommandType::PlayFlashFile,
        AudioVolumeProfile::Fixed,
        100,
        0,
        0,
        0,
        {0}
    };
    strlcpy(cmd.path, selectedFlashFile, sizeof(cmd.path));
    return xQueueSend(g_audioQueue, &cmd, 0) == pdTRUE ? AudioStartStatus::Queued : AudioStartStatus::ErrorQueueUnavailable;
}

// Карта для менеджера файлов (веб): смонтировать при необходимости
bool audioSdReady() {
    return ensureSdMounted(true);
}

// Диагностика карты: смонтирована ли, тип, объём, что лежит в /alarms и /system
bool audioSdSetMmcKhz(uint32_t khz) {
    if (audioIsPlaying()) return false;
    g_sdMmcKhz = khz;
    if (g_sdReady) invalidateSdMount();
    return ensureSdMounted(true);
}

void audioPrintSdInfo() {
    const bool ok = ensureSdMounted(true);
    Console.printf("\n[SD] Режим: %s. Пины: CLK=%d CMD/MOSI=%d D0/MISO=%d DAT3/CS=%d",
                   !ok ? "нет карты" : g_sdOnMmc ? "SDMMC, 1 бит" : "SPI (запасной)",
                   SD_SPI_SCK_PIN, SD_SPI_MOSI_PIN, SD_SPI_MISO_PIN, SD_SPI_CS_PIN);
    if (!ok) {
        Console.println("\n[SD] Карта НЕ смонтирована: нет карты, плохой контакт/питание или не FAT32 (exFAT/NTFS не читаются)");
        return;
    }
    const uint8_t t = sdCardType();
    Console.printf("\n[SD] Карта: %s, %llu МБ, занято %llu МБ из %llu МБ\n",
                   t == CARD_MMC ? "MMC" : t == CARD_SD ? "SDSC" : t == CARD_SDHC ? "SDHC/SDXC" : "неизвестно",
                   sdCardSize() / (1024ULL * 1024ULL), audioSdUsedBytes() / (1024ULL * 1024ULL), audioSdTotalBytes() / (1024ULL * 1024ULL));
    static const char* kDirs[] = {"/alarms", "/system", "/sfx"};
    for (const char* dir : kDirs) {
        File folder = audioSdFs().open(dir);
        if (!folder || !folder.isDirectory()) {
            Console.printf("[SD] %s — нет каталога\n", dir);
            continue;
        }
        unsigned n = 0;
        File f = folder.openNextFile();
        while (f) {
            if (!f.isDirectory()) {
                ++n;
                if (n <= 25) {
                    Console.printf("[SD] %s/%s  %u КБ%s\n", dir, f.name(), static_cast<unsigned>(f.size() / 1024),
                                   pathHasWavExtension(f.name()) ? "" : "  (не .wav — пропускается)");
                }
            }
            f.close();
            f = folder.openNextFile();
        }
        folder.close();
        Console.printf("[SD] %s — файлов: %u\n", dir, n);
    }
}

AudioStartStatus audioPlayFromSdTest() {
    if (g_audioQueue == nullptr) {
        return AudioStartStatus::ErrorQueueUnavailable;
    }
    if (!ensureSdMounted(true)) {
        return AudioStartStatus::ErrorSdCardUnavailable;
    }

    char foundPath[96] = {0};
    if (!findSdTestWav(foundPath, sizeof(foundPath))) {
        return AudioStartStatus::ErrorSdAudioNotFound;
    }

    AudioCommand cmd = {
        AudioCommandType::PlaySdFile,
        AudioVolumeProfile::Fixed,
        100,
        0,
        0,
        0,
        {0}
    };
    strlcpy(cmd.path, foundPath, sizeof(cmd.path));
    return xQueueSend(g_audioQueue, &cmd, 0) == pdTRUE ? AudioStartStatus::Queued : AudioStartStatus::ErrorQueueUnavailable;
}


// Прослушать приветствие, выбранное в настройках (или стандартное)
bool audioPlayGreeting() {
    if (g_audioQueue == nullptr || config.startup_melody == 0) return false;
    AudioCommand cmd = {AudioCommandType::PlaySdFile, AudioVolumeProfile::Notification, 100, 0, 0, 0, {0}};
    char path[96] = {0};
    if (ensureSdMounted() && resolveGreetingSdPath(path, sizeof(path))) {
        strlcpy(cmd.path, path, sizeof(cmd.path));
    } else if (ensureSdMounted() && audioSdFs().exists(SD_STARTUP_GREETING_WAV)) {
        strlcpy(cmd.path, SD_STARTUP_GREETING_WAV, sizeof(cmd.path));
    } else {
        cmd.type = AudioCommandType::PlayFlashFile;
        strlcpy(cmd.path, FLASH_STARTUP_GREETING_WAV, sizeof(cmd.path));
    }
    return xQueueSend(g_audioQueue, &cmd, 0) == pdTRUE;
}

bool audioPlayAlarmMelody(uint8_t melodyNumber, uint8_t alarmIndex) {
    const AudioVolumeProfile prof = alarmIndex == 2 ? AudioVolumeProfile::Alarm2 : AudioVolumeProfile::Alarm;
    if (g_audioQueue == nullptr) {
        return false;
    }

    if (melodyNumber == 0) {
        melodyNumber = 1;
    }

    char foundPath[96] = {0};
    if (findSdAlarmWavByMelody(melodyNumber, foundPath, sizeof(foundPath))) {
        AudioCommand cmd = {
            AudioCommandType::PlaySdFile,
            prof,
            100,
            0,
            0,
            0,
            {0}
        };
        strlcpy(cmd.path, foundPath, sizeof(cmd.path));
        if (xQueueSend(g_audioQueue, &cmd, 0) == pdTRUE) {
            Console.printf("\n[ALARM] Воспроизведение с microSD: %s", foundPath);
            return true;
        }
    }

    AudioCommand flashFallback = {
        AudioCommandType::PlayFlashFile,
        prof,
        100,
        0,
        0,
        0,
        {0}
    };
    strlcpy(flashFallback.path, FLASH_ALARM_WAV, sizeof(flashFallback.path));
    if (xQueueSend(g_audioQueue, &flashFallback, 0) == pdTRUE) {
        Console.print("\n[ALARM][WARN] microSD трек не найден, fallback: /alarm_default.wav из Flash FS");
        return true;
    }

    AudioCommand toneFallback = {
        AudioCommandType::PlayTestTone,
        prof,
        100,
        880,
        1200,
        0,
        {0}
    };
    if (xQueueSend(g_audioQueue, &toneFallback, 0) == pdTRUE) {
        Console.print("\n[ALARM][WARN] WAV не найден, fallback: тональный сигнал");
        return true;
    }

    Console.print("\n[ALARM][ERR] Не удалось запустить сигнал будильника");
    return false;
}

// Бой: файл выбранного набора (prefix + номер), иначе стандартный файл sdPath, иначе Flash
static bool playChimeByPathWithFallback(const char* sdPath, const char* chimeLabel,
                                        const char* setPrefix = nullptr, uint8_t setNumber = 0) {
    if (g_audioQueue == nullptr) {
        Console.printf("\n[AUDIO][BELL][ERR] %s: очередь недоступна", chimeLabel);
        return false;
    }

    char resolvedSdPath[96] = {0};
    const char* baseName = (sdPath && sdPath[0] == '/') ? (sdPath + 1) : sdPath;
    bool found = false;
    if (setPrefix && setNumber > 0) {
        found = findSdBellWav(setPrefix, setNumber, resolvedSdPath, sizeof(resolvedSdPath));
        if (!found) {
            Console.printf("\n[AUDIO][BELL][WARN] %s: нет /bells/%s%u__*.wav, играет стандартный бой",
                          chimeLabel, setPrefix, static_cast<unsigned>(setNumber));
        }
    }
    if (!found) found = resolveSdChimePath(baseName, resolvedSdPath, sizeof(resolvedSdPath));
    if (found) {
        AudioCommand sdCmd = {
            AudioCommandType::PlaySdFile,
            AudioVolumeProfile::Chime,
            100,
            0,
            0,
            0,
            {0}
        };
        strlcpy(sdCmd.path, resolvedSdPath, sizeof(sdCmd.path));
        if (xQueueSend(g_audioQueue, &sdCmd, 0) == pdTRUE) {
            Console.printf("\n[AUDIO][BELL] %s: microSD %s", chimeLabel, resolvedSdPath);
            return true;
        }
        Console.printf("\n[AUDIO][BELL][WARN] %s: не удалось поставить в очередь microSD %s", chimeLabel, resolvedSdPath);
    }

    if (ensureFlashFsMounted() && SPIFFS.exists(FLASH_CHIMES_WAV)) {
        AudioCommand flashCmd = {
            AudioCommandType::PlayFlashFile,
            AudioVolumeProfile::Chime,
            100,
            0,
            0,
            0,
            {0}
        };
        strlcpy(flashCmd.path, FLASH_CHIMES_WAV, sizeof(flashCmd.path));
        if (xQueueSend(g_audioQueue, &flashCmd, 0) == pdTRUE) {
            Console.printf("\n[AUDIO][BELL] %s: fallback Flash %s", chimeLabel, FLASH_CHIMES_WAV);
            return true;
        }
        Console.printf("\n[AUDIO][BELL][ERR] %s: не удалось поставить fallback %s", chimeLabel, FLASH_CHIMES_WAV);
        return false;
    }

    Console.printf("\n[AUDIO][BELL][WARN] %s: файл не найден (microSD/Flash), пропуск", chimeLabel);
    return false;
}

bool audioPlayChimeHourlyBell() {
    return playChimeByPathWithFallback(SD_CHIME_HOUR_WAV, "hourly_bell", "hour_", config.chime_hour);
}

bool audioPlayChimeQuarter() {
    return playChimeByPathWithFallback(SD_CHIME_QUARTER_WAV, "quarter", "quarter_", config.chime_quarter);
}

bool audioPlayChimeNoon() {
    if (g_audioQueue == nullptr || config.noon_melody == 0) return false;
    char path[96] = {0};
    if (!findSdBellWav("noon_", config.noon_melody, path, sizeof(path))) {
        Console.printf("\n[AUDIO][BELL][WARN] noon: нет /bells/noon_%u__*.wav, вместо мелодии — 12 ударов",
                      static_cast<unsigned>(config.noon_melody));
        return false;
    }
    AudioCommand cmd = {AudioCommandType::PlaySdFile, AudioVolumeProfile::Chime, 100, 0, 0, 0, {0}};
    strlcpy(cmd.path, path, sizeof(cmd.path));
    if (xQueueSend(g_audioQueue, &cmd, 0) != pdTRUE) return false;
    Console.printf("\n[AUDIO][BELL] noon: microSD %s", path);
    return true;
}

const char* audioStartStatusName(AudioStartStatus status) {
    return startStatusNameInternal(status);
}

bool audioIsPlaying() {
    return g_audioPlaybackActive;
}

AudioTestSource audioGetLastTestSource() {
    return g_lastTestSource;
}

const char* audioTestSourceName(AudioTestSource source) {
    return sourceName(source);
}
