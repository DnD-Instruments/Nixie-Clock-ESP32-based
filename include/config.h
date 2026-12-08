#pragma once

#include <Preferences.h>
#include <Arduino.h>
#include <NTPClient.h>

// Версия прошивки — генерируется из device_card.json (стандарт VERSIONING §10, §14):
// FW_VERSION_STR / FW_VERSION_FULL / FW_PRODUCT_ID — в version.h (build/generated).
#include "version.h"

// Размеры буферов

#define TIME_BUF_SIZE 64
#define TZ_BUF_SIZE 60
#define NTP_SERVER_SIZE 32

// OTA (локальная сеть)
// Пароль OTA и сети по умолчанию — не в исходниках: secrets.ini -> флаги сборки (scripts/secrets.py).
// Нет OTA_PASSWORD — OTA в сборке выключена.
#define OTA_WINDOW_MS 300000UL   // 5 минут
#define OTA_CONNECT_TIMEOUT_MS 12000UL

// Audio I2S (ESP32-S3 -> MAX98357A)
#define AUDIO_I2S_BCLK_PIN 48   // I2S BCLK
#define AUDIO_I2S_LRCLK_PIN 47  // I2S WS/LRCLK
#define AUDIO_I2S_DOUT_PIN 38    // I2S DOUT (data to DAC)

// microSD (SPI mode), разводка макета 0.1 (сверено 2026-12-01):
// слот 2 DAT3 -> CS, 3 CMD -> MOSI, 5 CLK -> SCK, 7 DAT0 -> MISO; DAT1/DAT2 не подключены
#define SD_SPI_SCK_PIN 8
#define SD_SPI_MOSI_PIN 16
#define SD_SPI_MISO_PIN 18
#define SD_SPI_CS_PIN 15

// Настройки таймера
#define TIMER_DIVIDER 80
#define TIMER_INTERVAL 3000000

// Статусы кнопки
#define BUTTON_NONE     0
#define BUTTON_PRESSED  1
#define BUTTON_LONG     2
#define BUTTON_VERY_LONG 3

// Часовые пояса по умолчанию
#define DEFAULT_TIMEZONE_OFFSET 1    // UTC+1 (Варшава)
#define DEFAULT_TIMEZONE_NAME "Europe/Warsaw"  //

struct AlarmSettings {
    uint8_t hour;
    uint8_t minute;
    bool enabled;
    uint8_t melody;  // Номер мелодии (индекс трека)
    uint8_t days_mask; // Биты дней недели для будильника 2 (Пн=0 .. Вс=6)
    bool once;         // Для будильника 1: одноразовый
};

enum ClockType : uint8_t {
    CLOCK_TYPE_NIXIE = 0,
    CLOCK_TYPE_NIXIE_HAND,
    CLOCK_TYPE_CYCLOTRON,
    CLOCK_TYPE_VERTICAL,
    CLOCK_TYPE_MECH_2,
    CLOCK_TYPE_MECH_PEND
};

enum Nix6OutputMode : uint8_t {
    NIX6_OUTPUT_STD = 0,          // ЧАС-МИН-СЕК-СЛУЖ, прямые биты
    NIX6_OUTPUT_REVERSE_INVERT    // СЕК-МИН-ЧАС-СЛУЖ, инверсия нибблов
};

enum UiControlMode : uint8_t {
    UI_CONTROL_BUTTON_ONLY = 1,
    UI_CONTROL_ENCODER_ONLY = 2,
    UI_CONTROL_ENCODER_BUTTON = 3
};


struct TimeConfig {
    // === ОСНОВНАЯ НАСТРОЙКА ===
    char timezone_name[32];           // "Europe/Moscow" - ОБЯЗАТЕЛЬНО! Локация часового пояса
    bool automatic_localtime;         // true = ezTime (online), false = локальная таблица (offline)
    
    // === ВЫЧИСЛЯЕМЫЕ ЗНАЧЕНИЯ (автоматически обновляются) ===
    int8_t current_offset;            // Текущее смещение UTC в часах (напр. +3, +4)
    bool current_dst_active;          // Текущий статус DST (true/false)
    
    // === РУЧНАЯ НАСТРОЙКА TIMEZONE (для option 100) ===
    int8_t manual_std_offset;         // Стандартное смещение для ручной зоны
    int8_t manual_dst_offset;         // DST смещение для ручной зоны
    uint8_t manual_dst_start_month;   // DST start: месяц (0 = DST отключен)
    uint8_t manual_dst_start_week;    // DST start: неделя
    uint8_t manual_dst_start_dow;     // DST start: день недели
    uint8_t manual_dst_start_hour;    // DST start: час
    uint8_t manual_dst_end_month;     // DST end: месяц
    uint8_t manual_dst_end_week;      // DST end: неделя
    uint8_t manual_dst_end_dow;       // DST end: день недели
    uint8_t manual_dst_end_hour;      // DST end: час
    
    // === СИНХРОНИЗАЦИЯ ===
    bool auto_sync_enabled;           // Автосинхронизация с NTP разрешена
    uint32_t last_ntp_sync;           // Время последней NTP синхронизации (UNIX time)
    uint8_t sync_failures;            // Счётчик неудачных синхронизаций

    // === ОФЛАЙН ПРАВИЛА (POSIX от ezTime) ===
    char tz_posix[64];                // POSIX-строка для локального времени
    char tz_posix_zone[32];           // Зона, для которой сохранены правила
    uint32_t tz_posix_updated;        // Время обновления (UNIX time)
    
    // === ДОПОЛНИТЕЛЬНЫЕ НАСТРОЙКИ ===
    bool manual_time_set;             // Время было установлено вручную
    
};

struct Config {
    // Настройки подключения
    // Сети до 1.14.0: SSID до 31, пароль до 31 символа. Не используются: при старте переносятся в
    // wifi_ssid/wifi_pass в конце структуры и очищаются. Место оставлено ради разметки.
    char wifi_ssid_v1[32];
    char wifi_pass_v1[32];
    char wifi_ssid_2_v1[32];
    char wifi_pass_2_v1[32];
    char ntp_server_1[NTP_SERVER_SIZE];
    char ntp_server_2[NTP_SERVER_SIZE];
    char ntp_server_3[NTP_SERVER_SIZE];
    
    // Настройки времени
    TimeConfig time_config;
    
    // Системные настройки
    char serial_number[12];         // [legacy] не используется: UNIT_SERIAL — в identity.h

    // Тип часов, разряды и разводка выходов — производные: задаются профилем изделия
    // (platform_profile.cpp) и перезаписываются при старте. Хранятся только ради раскладки.
    ClockType clock_type;
    uint8_t clock_digits;
    Nix6OutputMode nix6_output_mode;

    // Платформенные модули (включаются в инженерном меню)
    bool audio_module_enabled;      // Аудио / звук / будильник
    bool ir_sensor_enabled;         // Датчик движения (IR)
    UiControlMode ui_control_mode;  // Наличие и тип ручного управления

    // Пользовательские настройки звука
    uint8_t alarm_volume;           // 0..100
    uint8_t chime_volume;           // 0..100
    uint8_t chimes_per_hour;        // 0,1,2,4; 12 — 12-часовой бой
    uint8_t chime_active_start_hour; // 0..24
    uint8_t chime_active_end_hour;   // 0..24

    // Пользовательские настройки дисплея/освещенности
    bool brightness_control_enabled;
    uint16_t brightness_sensor_max;   // Калибровка верхнего порога (0..1023)
    uint16_t brightness_sensor_min;   // Калибровка нижнего порога (0..1023)
    uint8_t display_active_start_hour;   // workdays time_1 start, 0..24
    uint8_t display_active_end_hour;     // workdays time_1 end, 0..24
    uint8_t display_active_start_hour_2; // workdays time_2 start, 0..24
    uint8_t display_active_end_hour_2;   // workdays time_2 end, 0..24
    uint8_t display_holiday_active_start_hour;   // holidays time_1 start, 0..24
    uint8_t display_holiday_active_end_hour;     // holidays time_1 end, 0..24
    uint8_t display_holiday_active_start_hour_2; // holidays time_2 start, 0..24
    uint8_t display_holiday_active_end_hour_2;   // holidays time_2 end, 0..24

    // Параметры фильтра датчика освещенности
    uint8_t light_filter_samples;      // 1..64
    uint8_t light_sensor_resolution_bits; // [legacy] оставлено для совместимости конфигурации
    
    // Будильники
    AlarmSettings alarm1;
    AlarmSettings alarm2;

    // Громкость уведомлений вынесена в конец структуры для безопасной миграции
    // (чтобы не сдвигать существующие поля в сохранённых конфигурациях).
    uint8_t notification_volume;    // 0..100 (прочие звуки: BLE/SFX/системные уведомления)
    bool startup_sound_enabled;     // Включить приветственную мелодию при старте
    uint16_t soft_transition_ms;    // Плавная смена цифр, мс: 0 — выкл, до 600 (добавлено в конец)
    char service_password[16];      // Пароль раздела «Сервис» в вебе; пусто — открыт (добавлено в конец)
    uint8_t chime_active_start_hour_2; // Второй интервал боя [start,end); равные — выключен (добавлено в конец)
    uint8_t chime_active_end_hour_2;
    uint8_t time_12h;               // 1 — время на лампах в 12-часовом формате (добавлено в конец)
    uint8_t alarm2_volume;          // Громкость будильника 2, 0..100 (будильник 1 — alarm_volume)
    uint8_t startup_melody;         // Приветствие: 0 — нет, 1..99 — /system/system_N, 101..199 — мелодия будильника N-100, 255 — стандартное
    uint8_t light_sensor_module;    // 1 — датчик света установлен (I2C); 0 — нет, автояркость недоступна
    uint8_t sound_cfg_rev;          // 2 — поля alarm2_volume/startup_melody заполнены (могли лечь в бывший хвост-выравнивание)
    char access_password[33];       // Пароль доступа по сети (веб, OTA, точка доступа); пусто — первое включение, пароль не задан
    // Подсветка WS2812B (led_strip.cpp). led_cfg_rev == 1 — поля заполнены (могли лечь в бывший хвост-выравнивание)
    uint8_t led_cfg_rev;
    uint8_t led_module;             // 1 — лента установлена
    uint8_t led_on;
    uint8_t led_gradient;           // 1 — цвет авто (плывущий градиент), 0 — led_color
    uint8_t led_brightness;         // уставка 0..100 % при лампах на 100 %
    uint8_t led_reserved;           // не используется: светодиодов столько же, сколько ламп (clock_digits)
    uint8_t led_color[3];           // RGB
    // Плавное нарастание громкости будильника. alarm_ramp_rev == 1 — поле заполнено
    uint8_t alarm_ramp_rev;
    uint8_t alarm_ramp_mask;        // бит 0 — будильник 1, бит 1 — будильник 2: громкость 0 -> уставка за 15 с, логарифмически
    // Точка доступа: сколько работает после включения и после последнего действия через неё.
    // ap_cfg_rev == 1 — поле заполнено
    uint8_t ap_cfg_rev;
    uint8_t ap_minutes;             // 5/10/15/30/45/60; 0 — без ограничения
    // Датчик движения: на сколько включать погашенные лампы. motion_cfg_rev == 1 — поле заполнено
    uint8_t motion_cfg_rev;
    uint8_t motion_minutes;         // 0 — выкл; 1/3/5/10/15/30/60; 255 — до следующего интервала активности
    // Режим отпуска: часы идут и синхронизируются, но лампы, подсветка, звук и датчики выключены.
    // Сохраняется (переживает отключение питания). Выход — кнопка/энкодер или веб. vac_cfg_rev == 1 — поле заполнено
    uint8_t vac_cfg_rev;
    uint8_t vacation;               // 1 — включён
    // Работа Wi-Fi: 0 — подключаться к сети (как раньше); 1 — только для синхронизации времени
    // (подключение на время синхронизации, веб и OTA со стороны сети закрыты); 2 — выключен
    // (только точка доступа). wifi_cfg_rev == 1 — поле заполнено
    uint8_t wifi_cfg_rev;
    uint8_t wifi_mode;
    // Сети (с 1.14.0): SSID до 32 символов, пароль WPA2 до 63 — как допускает стандарт Wi-Fi
    char wifi_ssid[33];
    char wifi_pass[64];
    char wifi_ssid_2[33];   // вторая сеть (резервная)
    char wifi_pass_2[64];
    // Мелодии боя (с 1.14.2), номера файлов в /bells; 0 — стандартный звук:
    //   chime_hour    — удар: N — hour_N__*.wav, 0 — chime_hourly_bell.wav;
    //   chime_quarter — четверть: N — quarter_N__*.wav, 0 — chime_quarter.wav;
    //   noon_melody   — 12-часовой бой: N — noon_N__*.wav, 0 — нет (в 00:00 и 12:00 — 12 ударов).
    // chime_cfg_rev == 2 — поля заполнены
    uint8_t chime_cfg_rev;
    uint8_t chime_hour;
    uint8_t noon_melody;
    uint8_t chime_quarter;
};

enum HardwareSource { INTERNAL_RTC, EXTERNAL_DS3231 };

extern HardwareSource currentTimeSource;
extern Config config;
extern Preferences preferences;
extern NTPClient *timeClient;

// Название режима боя часов: 0 — выкл, 1 — часовой, 2 — получасовой, 4 — четвертной,
// 12 — 12-часовой (только в полночь и полдень, отдельной мелодией)
inline const char* chimeModeName(uint8_t perHour) {
    switch (perHour) {
        case 0: return "выкл";
        case 1: return "часовой";
        case 2: return "получасовой";
        case 4: return "четвертной";
        case 12: return "12-часовой";
        default: return "?";
    }
}

// Интервалы боя текстом: «08-12, 14-22» / «08-22» (для меню и журнала)
void formatBellIntervals(char* out, size_t outSize);

// Пароль доступа по сети (веб, OTA, точка доступа). Пустая строка — первое включение:
// веб открыт только для задания пароля и WiFi, OTA выключена, точка доступа без пароля.
const char* accessPassword();
bool accessPasswordSet();
// Сменить пароль (8..32 печатных символа без пробелов); пустая строка — сбросить (снова первое включение)
bool setAccessPassword(const char* pw);

void initConfiguration();
void setDefaultConfig();
// Сохранить настройки. Запись во флеш на 0,1-0,2 с останавливает оба ядра (кэш флеша выключен),
// и звук проваливается. Поэтому запись отложенная: через 1 с после последнего изменения
// (подряд идущие правки — одной записью), а пока играет звук — после его окончания (не дольше 2 мин).
void saveConfig();
void configSaveService();   // из loop(): выполнить отложенную запись, когда пора
void configFlush();         // записать сейчас, если есть несохранённое (перед перезагрузкой)
void initNTPClient();
void updateNTPServer(uint8_t index, const char* server);

// Функции для работы с часовыми поясами
bool initTimezone();             // Инициализация Timezone
time_t utcToLocal(time_t utc);   // Конвертация UTC → Local
time_t localToUtc(time_t local); // Конвертация Local → UTC
bool setTimezone(const char* tz_name); // Установка пояса по имени
bool setTimezoneOffset(int8_t offset); // Установка по смещению
void updateDSTStatus();          // Обновление статуса DST