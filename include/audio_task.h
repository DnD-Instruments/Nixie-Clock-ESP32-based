#pragma once

#include <Arduino.h>

#include <FS.h>

enum class AudioTestSource : uint8_t {
	None = 0,
	FlashWav,
	Tone
};

enum class AudioSfxId : uint8_t {
	BleEnabled = 0,
	BleDisabled,
	BleConnected,
	BleDisconnected,
	OperationOk,
	OperationError
};

enum class AudioStartStatus : uint8_t {
	Queued = 0,
	ErrorQueueUnavailable,
	ErrorFlashFsUnavailable,
	ErrorFlashFileNotFound,
	ErrorSdCardUnavailable,
	ErrorSdAudioNotFound
};

void audioTaskStart();
bool audioTaskIsRunning();
void audioTaskStop();

bool audioPlayTestFallback();
bool audioPlayTestTone(uint16_t frequencyHz = 880, uint16_t durationMs = 1200, uint8_t volumePercent = 100);
bool audioPlaySfx(AudioSfxId id);
AudioStartStatus audioPlayFromFlashTest();
AudioStartStatus audioPlayFromSdTest();
void audioPrintSdInfo();
bool audioSdSetMmcKhz(uint32_t khz);   // переподключить карту на другой частоте SDMMC (до перезагрузки)
fs::FS& audioSdFs();         // карта: SDMMC или запасной SPI
uint64_t audioSdTotalBytes();
uint64_t audioSdUsedBytes();
bool audioSdReady();        // карта смонтирована (для менеджера файлов)   // команда sd: диагностика карты
bool audioPlayAlarmMelody(uint8_t melodyNumber, uint8_t alarmIndex = 1);   // громкость своего будильника
bool audioPlayGreeting();   // прослушать выбранное приветствие
bool audioPlayChimeHourlyBell();
bool audioPlayChimeQuarter();
// Мелодия 12-часового боя (config.noon_melody). false — не выбрана или нет файла: тогда бьют 12 ударов
bool audioPlayChimeNoon();
void audioStopPlayback();
// Нарастание громкости будильника: с этого момента за 15 с от −40 дБ до уставки (только звуки будильников)
void audioAlarmRamp(bool on);
void audioDiagTake(uint32_t& underruns, uint32_t& readMaxUs, uint32_t& shortReads);   // за секунду (и сброс)
uint32_t audioTxDoneTotal();       // всего отыгранных буферов DMA (диагностика)   // самая долгая пауза подачи звука, мс (и сброс)
bool audioIsPlaying();
AudioTestSource audioGetLastTestSource();
const char* audioTestSourceName(AudioTestSource source);
const char* audioStartStatusName(AudioStartStatus status);
