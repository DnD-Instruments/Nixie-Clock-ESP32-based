#include "console_io.h"
#include "led_strip.h"
#include "config.h"
#include "hardware.h"
#include "time_utils.h"  // Для ntpUDP
#include "platform_profile.h"
#include "motion_sensor.h"
#include "audio_task.h"
#include "diag.h"

WiFiUDP ntpUDP;           
NTPClient *timeClient = nullptr;

Preferences preferences;
Config config;

namespace {

constexpr const char* kConfigPrefsNamespace = "config";
constexpr const char* kConfigPrefsPartition = "cfg_nvs";

// ===== Две копии настроек с контрольной суммой (MEMORY_PROTECTION §6) =====
// «data» + «meta» — основная, «data_b» + «meta_b» — резервная. meta = {номер записи, длина, CRC}.
// Арбитраж при старте: целая копия с бо́льшим номером — истина; битая чинится из целой.
// Старые часы без meta (до 1.9.1) читаются как раньше; первая запись создаст обе копии.
struct ConfigMeta { uint32_t seq; uint32_t len; uint32_t crc; };
static uint32_t g_cfgSeq = 0;

static uint32_t cfgCrc(const uint8_t* p, size_t n) {
  uint32_t h = 2166136261u;   // FNV-1a
  for (size_t i = 0; i < n; ++i) { h ^= p[i]; h *= 16777619u; }
  return h;
}

// Копия целая? Тогда blob/meta заполнены. blob выделяется здесь, освобождает вызывающий.
static bool cfgReadCopy(const char* dataKey, const char* metaKey, uint8_t*& blob, ConfigMeta& meta) {
  blob = nullptr;
  const size_t len = preferences.getBytesLength(dataKey);
  if (len == 0 || len > 4096 || preferences.getBytesLength(metaKey) != sizeof(ConfigMeta)) return false;
  preferences.getBytes(metaKey, &meta, sizeof(meta));
  if (meta.len != len) return false;
  blob = static_cast<uint8_t*>(malloc(len));
  if (!blob) return false;
  preferences.getBytes(dataKey, blob, len);
  if (cfgCrc(blob, len) != meta.crc) { free(blob); blob = nullptr; return false; }
  return true;
}

// Записать текущие настройки в обе копии (preferences уже открыт). Сначала основная, затем
// резервная: оборванная запись портит только одну из них.
static void cfgWriteBoth() {
  // Снимок: задача синхронизации (ядро 0) может менять config, пока мы пишем. CRC и обе копии —
  // от одного и того же снимка, иначе копия с чужим CRC при старте была бы отброшена.
  static Config snap;
  memcpy(&snap, &config, sizeof(snap));
  ConfigMeta meta = {++g_cfgSeq, static_cast<uint32_t>(sizeof(snap)),
                     cfgCrc(reinterpret_cast<const uint8_t*>(&snap), sizeof(snap))};
  // Каждая копия — данные + метка; не записалась (флеш полон, сбой NVS) — в журнал и счётчик.
  // Вторая копия остаётся прежней целой, при старте выберется она.
  const bool okA = preferences.putBytes("data", &snap, sizeof(snap)) == sizeof(snap) &&
                   preferences.putBytes("meta", &meta, sizeof(meta)) == sizeof(meta);
  const bool okB = preferences.putBytes("data_b", &snap, sizeof(snap)) == sizeof(snap) &&
                   preferences.putBytes("meta_b", &meta, sizeof(meta)) == sizeof(meta);
  if (!okA || !okB) {
    diagCount(DIAG_NVS_FAIL);
    Console.printf("\n[CONFIG][ERR] Запись настроек во флеш не удалась (копия %s)", !okA && !okB ? "A и B" : !okA ? "A" : "B");
  }
}

static void cfgArbitrate() {
  uint8_t* a = nullptr;
  uint8_t* b = nullptr;
  ConfigMeta ma = {}, mb = {};
  const bool okA = cfgReadCopy("data", "meta", a, ma);
  const bool okB = cfgReadCopy("data_b", "meta_b", b, mb);
  const bool hasMetaA = preferences.getBytesLength("meta") == sizeof(ConfigMeta);
  if (okB && (!okA || mb.seq > ma.seq)) {
    // резервная новее или основная битая — восстанавливаем основную из резервной
    preferences.putBytes("data", b, mb.len);
    preferences.putBytes("meta", &mb, sizeof(mb));
    Console.printf("\n[SYSTEM][WARN] Настройки: основная копия %s — восстановлена из резервной",
                   okA ? "старее резервной" : "повреждена");
  } else if (!okA && hasMetaA) {
    Console.print("\n[SYSTEM][ERR] Настройки: обе копии повреждены — читаю основную как есть");
  }
  g_cfgSeq = okA && okB ? (ma.seq > mb.seq ? ma.seq : mb.seq) : (okA ? ma.seq : (okB ? mb.seq : 0));
  free(a);
  free(b);
}

bool beginConfigPreferences(bool readOnly) {
  if (preferences.begin(kConfigPrefsNamespace, readOnly, kConfigPrefsPartition)) {
    return true;
  }

  Console.print("\n[SYSTEM][WARN] Раздел cfg_nvs недоступен, fallback на default NVS");
  return preferences.begin(kConfigPrefsNamespace, readOnly);
}

// Layout до добавления пользовательских настроек звука/дисплея.
// Нужен для корректной миграции без сдвига alarm1/alarm2.
struct ConfigLegacyV1 {
  char wifi_ssid[32];
  char wifi_pass[32];
  char wifi_ssid_2[32];
  char wifi_pass_2[32];
  char ntp_server_1[NTP_SERVER_SIZE];
  char ntp_server_2[NTP_SERVER_SIZE];
  char ntp_server_3[NTP_SERVER_SIZE];
  TimeConfig time_config;
  char serial_number[12];
  ClockType clock_type;
  uint8_t clock_digits;
  Nix6OutputMode nix6_output_mode;
  bool audio_module_enabled;
  bool ir_sensor_enabled;
  UiControlMode ui_control_mode;
  AlarmSettings alarm1;
  AlarmSettings alarm2;
};

// Значения по умолчанию только для полей, которых нет в сохранённой конфигурации размера storedSize
// (0 — все). Поле новое, если сохранённый блок не накрывает его целиком — с учётом выравнивания:
// новые uint8 могли лечь в бывший хвост структуры. Раньше здесь затирались все настройки разом.
#define CFG_NEW_FIELD(f) (storedSize < offsetof(Config, f) + sizeof(config.f))
void applyNewUserSettingsDefaults(size_t storedSize) {
  if (CFG_NEW_FIELD(alarm_volume)) config.alarm_volume = 50;
  if (CFG_NEW_FIELD(chime_volume)) config.chime_volume = 50;
  if (CFG_NEW_FIELD(notification_volume)) config.notification_volume = 50;
  if (CFG_NEW_FIELD(chimes_per_hour)) config.chimes_per_hour = 1;
  if (CFG_NEW_FIELD(chime_active_start_hour)) config.chime_active_start_hour = 0;
  if (CFG_NEW_FIELD(chime_active_end_hour)) config.chime_active_end_hour = 24;

  if (CFG_NEW_FIELD(brightness_control_enabled)) config.brightness_control_enabled = false;
  if (CFG_NEW_FIELD(brightness_sensor_max)) config.brightness_sensor_max = 300;   // лк
  if (CFG_NEW_FIELD(brightness_sensor_min)) config.brightness_sensor_min = 10;    // лк
  if (CFG_NEW_FIELD(display_active_start_hour)) config.display_active_start_hour = 0;
  if (CFG_NEW_FIELD(display_active_end_hour)) config.display_active_end_hour = 24;
  if (CFG_NEW_FIELD(display_active_start_hour_2)) config.display_active_start_hour_2 = 0;
  if (CFG_NEW_FIELD(display_active_end_hour_2)) config.display_active_end_hour_2 = 0;
  if (CFG_NEW_FIELD(display_holiday_active_start_hour)) config.display_holiday_active_start_hour = 0;
  if (CFG_NEW_FIELD(display_holiday_active_end_hour)) config.display_holiday_active_end_hour = 24;
  if (CFG_NEW_FIELD(display_holiday_active_start_hour_2)) config.display_holiday_active_start_hour_2 = 0;
  if (CFG_NEW_FIELD(display_holiday_active_end_hour_2)) config.display_holiday_active_end_hour_2 = 0;

  if (CFG_NEW_FIELD(light_filter_samples)) config.light_filter_samples = 8;
  if (CFG_NEW_FIELD(light_sensor_resolution_bits)) config.light_sensor_resolution_bits = 10;
  if (CFG_NEW_FIELD(startup_sound_enabled)) config.startup_sound_enabled = true;
  if (CFG_NEW_FIELD(soft_transition_ms)) config.soft_transition_ms = 150;
  if (CFG_NEW_FIELD(alarm2_volume)) config.alarm2_volume = 50;
  if (CFG_NEW_FIELD(startup_melody)) config.startup_melody = 255;
  if (CFG_NEW_FIELD(sound_cfg_rev)) config.sound_cfg_rev = 3;
}

} // namespace

void initConfiguration() {
  beginConfigPreferences(false);
  
  cfgArbitrate();   // две копии: выбрать целую и новую, битую починить
  size_t stored_size = preferences.getBytesLength("data");

  // Одноразовая миграция: если в выделенном cfg_nvs ничего нет,
  // пробуем подтянуть ранее сохранённую конфигурацию из default NVS.
  if (stored_size == 0) {
    Preferences legacyPrefs;
    if (legacyPrefs.begin(kConfigPrefsNamespace, true)) {
      const size_t legacy_size = legacyPrefs.getBytesLength("data");
      if (legacy_size > 0 && legacy_size <= sizeof(config)) {
        Config legacyBlob = {};
        legacyPrefs.getBytes("data", &legacyBlob, legacy_size);
        preferences.putBytes("data", &legacyBlob, legacy_size);
        stored_size = preferences.getBytesLength("data");
        Console.printf("\n[SYSTEM] Миграция config в cfg_nvs: %u байт", static_cast<unsigned>(legacy_size));
      }
      legacyPrefs.end();
    }
  }
  
  // Проверяем, есть ли сохраненная конфигурация
  if(stored_size == 0) {
    // Нет конфигурации - устанавливаем defaults
    Console.print("\n\n[SYSTEM] Конфигурация не найдена, создаём новую");
    setDefaultConfig();
  } else if (stored_size != sizeof(config)) {
    // Размер изменился - нужна миграция
    Console.printf("\n\n[SYSTEM] Размер конфигурации изменился: %d -> %d байт", stored_size, sizeof(config));
    Console.print("\n[SYSTEM] Выполняется миграция конфигурации...");

    // Специальная миграция со старого layout, чтобы не потерять будильники.
    if (stored_size == sizeof(ConfigLegacyV1)) {
      ConfigLegacyV1 oldCfg = {};
      preferences.getBytes("data", &oldCfg, sizeof(oldCfg));
      memset(&config, 0, sizeof(config));

      strlcpy(config.wifi_ssid, oldCfg.wifi_ssid, sizeof(oldCfg.wifi_ssid));
      strlcpy(config.wifi_pass, oldCfg.wifi_pass, sizeof(oldCfg.wifi_pass));
      strlcpy(config.wifi_ssid_2, oldCfg.wifi_ssid_2, sizeof(oldCfg.wifi_ssid_2));
      strlcpy(config.wifi_pass_2, oldCfg.wifi_pass_2, sizeof(oldCfg.wifi_pass_2));
      memcpy(config.ntp_server_1, oldCfg.ntp_server_1, sizeof(config.ntp_server_1));
      memcpy(config.ntp_server_2, oldCfg.ntp_server_2, sizeof(config.ntp_server_2));
      memcpy(config.ntp_server_3, oldCfg.ntp_server_3, sizeof(config.ntp_server_3));

      config.time_config = oldCfg.time_config;
      memcpy(config.serial_number, oldCfg.serial_number, sizeof(config.serial_number));

      config.clock_type = oldCfg.clock_type;
      config.clock_digits = oldCfg.clock_digits;
      config.nix6_output_mode = oldCfg.nix6_output_mode;
      config.audio_module_enabled = oldCfg.audio_module_enabled;
      config.ir_sensor_enabled = oldCfg.ir_sensor_enabled;
      config.ui_control_mode = oldCfg.ui_control_mode;

      config.alarm1 = oldCfg.alarm1;
      config.alarm2 = oldCfg.alarm2;

      applyNewUserSettingsDefaults(0);
      Console.print("\n[SYSTEM] Применена точная миграция legacy-конфигурации (с сохранением будильников)");
    } else {
      // Универсальная миграция (best effort)
      size_t copy_size = (stored_size < sizeof(config)) ? stored_size : sizeof(config);
      memset(&config, 0, sizeof(config));
      preferences.getBytes("data", &config, copy_size);

      if (stored_size < sizeof(config)) {
        applyNewUserSettingsDefaults(stored_size);   // только новые поля, старые настройки сохраняются
      }
    }
    
    // Инициализируем новые поля значениями по умолчанию
    if (config.time_config.manual_std_offset == 0 && config.time_config.manual_dst_offset == 0) {
      // Новые поля не были инициализированы - устанавливаем defaults
      config.time_config.manual_std_offset = 0;
      config.time_config.manual_dst_offset = 0;
      config.time_config.manual_dst_start_month = 0;
      config.time_config.manual_dst_start_week = 0;
      config.time_config.manual_dst_start_dow = 0;
      config.time_config.manual_dst_start_hour = 0;
      config.time_config.manual_dst_end_month = 0;
      config.time_config.manual_dst_end_week = 0;
      config.time_config.manual_dst_end_dow = 0;
      config.time_config.manual_dst_end_hour = 0;
    }

    // Инициализация офлайн правил (POSIX)
    if (config.time_config.tz_posix[0] == '\0') {
      config.time_config.tz_posix[0] = '\0';
      config.time_config.tz_posix_zone[0] = '\0';
      config.time_config.tz_posix_updated = 0;
    }

    // Инициализация новых NTP серверов (NTP2/NTP3)
    if (config.ntp_server_1[0] == '\0') {
      strlcpy(config.ntp_server_1, "pool.ntp.org", sizeof(config.ntp_server_1));
    }
    if (config.ntp_server_2[0] == '\0') {
      strlcpy(config.ntp_server_2, "time.google.com", sizeof(config.ntp_server_2));
    }
    if (config.ntp_server_3[0] == '\0') {
      strlcpy(config.ntp_server_3, "time.cloudflare.com", sizeof(config.ntp_server_3));
    }

    // Инициализация настроек типа часов
    if (config.clock_digits == 0 || config.clock_digits > 6) {
      config.clock_digits = 6;
    }
    if (config.clock_type > CLOCK_TYPE_MECH_PEND) {
      config.clock_type = CLOCK_TYPE_NIXIE;
    }
    if (config.nix6_output_mode > NIX6_OUTPUT_REVERSE_INVERT) {
      config.nix6_output_mode = NIX6_OUTPUT_STD;
    }

    // Новые платформенные поля отсутствовали в старой версии структуры
    {
      const size_t storedSize = stored_size;
      if (CFG_NEW_FIELD(audio_module_enabled)) config.audio_module_enabled = true;
      if (CFG_NEW_FIELD(ir_sensor_enabled)) config.ir_sensor_enabled = false;
      if (CFG_NEW_FIELD(ui_control_mode)) config.ui_control_mode = UI_CONTROL_ENCODER_BUTTON;
    }

    if (config.ui_control_mode < UI_CONTROL_BUTTON_ONLY || config.ui_control_mode > UI_CONTROL_ENCODER_BUTTON) {
      config.ui_control_mode = UI_CONTROL_ENCODER_BUTTON;
    }

    // Инициализация новых полей будильников
    if (config.alarm1.melody == 0) config.alarm1.melody = 1;
    if (config.alarm2.melody == 0) config.alarm2.melody = 1;
    if (config.alarm1.days_mask == 0) config.alarm1.days_mask = 0x7F;
    if (config.alarm2.days_mask == 0) config.alarm2.days_mask = 0x7F;
    // alarm1.once по умолчанию = false
    
    // Пересохраняем с новым размером — в обе копии с контрольной суммой
    cfgWriteBoth();
    Console.print("\n[SYSTEM] Миграция завершена");
  } else {
    // Загружаем сохраненную конфигурацию
    preferences.getBytes("data", &config, sizeof(config));
    Console.print("\n\n[SYSTEM] Конфигурация загружена из памяти");
  }
  
  preferences.end();

  // Гарантируем корректные значения новых полей
  if (config.alarm1.melody == 0) config.alarm1.melody = 1;
  if (config.alarm2.melody == 0) config.alarm2.melody = 1;
  if (config.alarm1.days_mask == 0) config.alarm1.days_mask = 0x7F;
  if (config.alarm2.days_mask == 0) config.alarm2.days_mask = 0x7F;

  if (config.ntp_server_1[0] == '\0') {
    strlcpy(config.ntp_server_1, "pool.ntp.org", sizeof(config.ntp_server_1));
  }
  if (config.ntp_server_2[0] == '\0') {
    strlcpy(config.ntp_server_2, "time.google.com", sizeof(config.ntp_server_2));
  }
  if (config.ntp_server_3[0] == '\0') {
    strlcpy(config.ntp_server_3, "time.cloudflare.com", sizeof(config.ntp_server_3));
  }

  if (config.nix6_output_mode > NIX6_OUTPUT_REVERSE_INVERT) {
    config.nix6_output_mode = NIX6_OUTPUT_STD;
  }

  if (config.ui_control_mode < UI_CONTROL_BUTTON_ONLY || config.ui_control_mode > UI_CONTROL_ENCODER_BUTTON) {
    config.ui_control_mode = UI_CONTROL_ENCODER_BUTTON;
  }

  if (config.alarm_volume > 100) config.alarm_volume = 50;
  if (config.chime_volume > 100) config.chime_volume = 50;
  if (config.notification_volume > 100) config.notification_volume = 50;
  if (!(config.chimes_per_hour == 0 || config.chimes_per_hour == 1 || config.chimes_per_hour == 2 || config.chimes_per_hour == 4 ||
        config.chimes_per_hour == 12)) {
    config.chimes_per_hour = 1;
  }
  if (config.chime_active_start_hour > 24) config.chime_active_start_hour = 0;
  if (config.chime_active_start_hour_2 > 24 || config.chime_active_end_hour_2 > 24) {
    config.chime_active_start_hour_2 = 0;
    config.chime_active_end_hour_2 = 0;
  }
  if (config.chime_active_end_hour > 24) config.chime_active_end_hour = 24;

  if (config.brightness_sensor_min >= config.brightness_sensor_max) {
    config.brightness_sensor_min = 10;
    config.brightness_sensor_max = 300;
  }
  if (config.display_active_start_hour > 24) config.display_active_start_hour = 0;
  if (config.display_active_end_hour > 24) config.display_active_end_hour = 24;
  if (config.display_active_start_hour_2 > 24) config.display_active_start_hour_2 = 0;
  if (config.display_active_end_hour_2 > 24) config.display_active_end_hour_2 = 0;
  if (config.display_holiday_active_start_hour > 24) config.display_holiday_active_start_hour = 0;
  if (config.display_holiday_active_end_hour > 24) config.display_holiday_active_end_hour = 24;
  if (config.display_holiday_active_start_hour_2 > 24) config.display_holiday_active_start_hour_2 = 0;
  if (config.display_holiday_active_end_hour_2 > 24) config.display_holiday_active_end_hour_2 = 0;

  if (config.light_filter_samples == 0 || config.light_filter_samples > 64) {
    config.light_filter_samples = 8;
  }
  if (config.light_sensor_resolution_bits < 9 || config.light_sensor_resolution_bits > 12) {
    config.light_sensor_resolution_bits = 10;
  }

  // Если конфигурация была старой (меньше текущего размера структуры),
  // гарантийно задаём новое поле `startup_sound_enabled` и сохраняем.
  if (stored_size == 0 || stored_size < sizeof(config)) {
    config.startup_sound_enabled = true;
    if (stored_size <= offsetof(Config, soft_transition_ms)) {
      config.soft_transition_ms = 150;  // поле появилось в 1.5.1-a
    }
    saveConfig();
  }
  if (config.time_12h > 1) config.time_12h = 0;
  if (stored_size != 0 && stored_size < offsetof(Config, access_password) + sizeof(config.access_password)) {
    // Часы, уже работавшие до появления смены пароля, продолжают входить по паролю сборки
#ifdef OTA_PASSWORD
    strlcpy(config.access_password, OTA_PASSWORD, sizeof(config.access_password));
#endif
    saveConfig();
  }
  {   // пароль доступа: только печатные символы и конец строки, иначе — пустой (первое включение)
    bool okPw = memchr(config.access_password, 0, sizeof(config.access_password)) != nullptr;
    for (size_t i = 0; okPw && config.access_password[i]; ++i) {
      const char c = config.access_password[i];
      okPw = c > 0x20 && c < 0x7F;
    }
    if (!okPw) memset(config.access_password, 0, sizeof(config.access_password));
  }
  if (config.light_sensor_module > 1) config.light_sensor_module = 0;
  // Поля 1.8: громкость второго будильника и номер приветствия (раньше — общий будильник и вкл/выкл)
  // sizeof(Config) мог не вырасти (поля легли в выравнивание), поэтому смотрим на метку, а не на размер
  if (stored_size <= offsetof(Config, alarm2_volume) || config.sound_cfg_rev < 2) {
    config.alarm2_volume = config.alarm_volume;
    config.startup_melody = config.startup_sound_enabled ? 255 : 0;
    config.sound_cfg_rev = 2;
    saveConfig();
  }
  if (config.alarm2_volume > 100) config.alarm2_volume = 50;
  if (config.startup_melody > 99 && config.startup_melody != 255 && (config.startup_melody < 101 || config.startup_melody > 199)) config.startup_melody = 255;
  config.startup_sound_enabled = config.startup_melody != 0;
  // Метка 3: пороги автояркости — в люксах (VEML7700). Старые были в условных единицах
  // аналогового датчика 0..1023 — один раз заменяем на типичные: темно 10 лк, светло 300 лк.
  if (config.sound_cfg_rev < 3) {
    config.brightness_sensor_min = 10;
    config.brightness_sensor_max = 300;
    config.sound_cfg_rev = 3;
    saveConfig();
  }
  if (config.alarm_ramp_rev != 1) {   // нарастание громкости будильников появилось после 1.9.0
    config.alarm_ramp_rev = 1;
    config.alarm_ramp_mask = 0x03;   // по умолчанию у обоих включено
    saveConfig();
  }
  config.alarm_ramp_mask &= 0x03;
  if (config.ap_cfg_rev != 1) {   // время работы точки доступа появилось после 1.10.3
    config.ap_cfg_rev = 1;
    config.ap_minutes = 10;
    saveConfig();
  }
  if (config.ap_minutes > 60) config.ap_minutes = 10;
  if (config.motion_cfg_rev != 1) {   // включение ламп по движению появилось после 1.11.0
    config.motion_cfg_rev = 1;
    config.motion_minutes = 0;        // выкл: датчик есть не на всех часах
    saveConfig();
  }
  if (!motionMinutesValid(config.motion_minutes)) config.motion_minutes = 0;
  if (config.vac_cfg_rev != 1) {   // режим отпуска появился после 1.12.0
    config.vac_cfg_rev = 1;
    config.vacation = 0;
    saveConfig();
  }
  if (config.vacation > 1) config.vacation = 0;
  if (config.wifi_cfg_rev != 1) {   // режим работы Wi-Fi появился после 1.12.2
    config.wifi_cfg_rev = 1;
    config.wifi_mode = 0;
    saveConfig();
  }
  if (config.wifi_mode > 2) config.wifi_mode = 0;
  if (config.chime_cfg_rev != 2) {   // выбор мелодий боя появился после 1.14.1
    if (config.chime_cfg_rev != 1) {   // rev 1 — промежуточная сборка: удар и четверть одним набором
      config.chime_hour = 0;
      config.noon_melody = 0;
    }
    config.chime_quarter = config.chime_hour;
    config.chime_cfg_rev = 2;
    saveConfig();
  }
  if (config.chime_hour > 99) config.chime_hour = 0;
  if (config.chime_quarter > 99) config.chime_quarter = 0;
  if (config.noon_melody > 99) config.noon_melody = 0;
  // Сети до 1.14.0 лежали в коротких полях (*_v1): перенести в новые (длиннее) и очистить старые
  if (config.wifi_ssid_v1[0] || config.wifi_pass_v1[0] || config.wifi_ssid_2_v1[0] || config.wifi_pass_2_v1[0]) {
    auto move = [](char* dst, size_t dstSize, char* src, size_t srcSize) {
      char tmp[64] = {};
      memcpy(tmp, src, srcSize < sizeof(tmp) - 1 ? srcSize : sizeof(tmp) - 1);
      if (tmp[0]) strlcpy(dst, tmp, dstSize);
      memset(src, 0, srcSize);
    };
    move(config.wifi_ssid, sizeof(config.wifi_ssid), config.wifi_ssid_v1, sizeof(config.wifi_ssid_v1));
    move(config.wifi_pass, sizeof(config.wifi_pass), config.wifi_pass_v1, sizeof(config.wifi_pass_v1));
    move(config.wifi_ssid_2, sizeof(config.wifi_ssid_2), config.wifi_ssid_2_v1, sizeof(config.wifi_ssid_2_v1));
    move(config.wifi_pass_2, sizeof(config.wifi_pass_2), config.wifi_pass_2_v1, sizeof(config.wifi_pass_2_v1));
    Console.print("\n[CONFIG] Сети Wi-Fi перенесены в новые поля (SSID до 32, пароль до 63 символов)");
    saveConfig();
  }
  // Пояс по городу — правила всегда сверяются с интернетом (отдельного переключателя больше нет)
  if (strcmp(config.time_config.timezone_name, "MANUAL") != 0) config.time_config.automatic_localtime = true;
  if (config.led_cfg_rev != 1) {   // поля подсветки появились после 1.9.0
    ledStripDefaults();
    saveConfig();
  }
  if (config.led_module > 1) config.led_module = 0;
  if (config.led_brightness > 100) config.led_brightness = 40;
  if (config.soft_transition_ms > 600) {
    config.soft_transition_ms = 150;
  }

  platformRefreshCapabilities();
  initNTPClient();
}

void initNTPClient() {
    if (!timeClient) {
    timeClient = new NTPClient(ntpUDP, config.ntp_server_1, 0);
    Console.printf("\n[NTP] Клиент инициализирован. Базовый сервер: %s", config.ntp_server_1);
    }
}

void updateNTPServer(uint8_t index, const char* server) {
  char* target = nullptr;
  size_t targetSize = 0;

  switch (index) {
    case 1:
      target = config.ntp_server_1;
      targetSize = sizeof(config.ntp_server_1);
      break;
    case 2:
      target = config.ntp_server_2;
      targetSize = sizeof(config.ntp_server_2);
      break;
    case 3:
      target = config.ntp_server_3;
      targetSize = sizeof(config.ntp_server_3);
      break;
    default:
      Console.print("\n[Config] Ошибка: неверный индекс NTP сервера");
      return;
  }

  strlcpy(target, server, targetSize);

  if (index == 1) {
    if (timeClient) {
      delete timeClient;
      timeClient = nullptr;
    }
    initNTPClient();
  }

  saveConfig();
  Console.printf("\n[Config] NTP сервер %d обновлён: %s", index, server);
}

void setDefaultConfig() {
  // Серийный номер и аппаратная конфигурация больше не часть пользовательских настроек:
  // UNIT_SERIAL — в записи идентичности (identity.cpp), тип часов и разводка — из профиля.
  char saved_serial[sizeof(config.serial_number)];
  strlcpy(saved_serial, config.serial_number, sizeof(saved_serial));

  ClockType saved_clock_type = config.clock_type;
  uint8_t saved_clock_digits = config.clock_digits;
  Nix6OutputMode saved_nix6_output_mode = config.nix6_output_mode;
  char saved_access_password[sizeof(config.access_password)];   // сброс настроек пароль доступа не трогает
  memcpy(saved_access_password, config.access_password, sizeof(saved_access_password));

  memset(&config, 0, sizeof(config));
  memcpy(config.access_password, saved_access_password, sizeof(config.access_password));
    
    // WiFi
    // Сети по умолчанию — из secrets.ini (флаги сборки), в исходниках их нет
#ifdef DEFAULT_WIFI_SSID_1
    strlcpy(config.wifi_ssid, DEFAULT_WIFI_SSID_1, sizeof(config.wifi_ssid));
#endif
#ifdef DEFAULT_WIFI_PASS_1
    strlcpy(config.wifi_pass, DEFAULT_WIFI_PASS_1, sizeof(config.wifi_pass));
#endif
#ifdef DEFAULT_WIFI_SSID_2
    strlcpy(config.wifi_ssid_2, DEFAULT_WIFI_SSID_2, sizeof(config.wifi_ssid_2));
#endif
#ifdef DEFAULT_WIFI_PASS_2
    strlcpy(config.wifi_pass_2, DEFAULT_WIFI_PASS_2, sizeof(config.wifi_pass_2));
#endif
    strlcpy(config.ntp_server_1, "pool.ntp.org", sizeof(config.ntp_server_1));
    strlcpy(config.ntp_server_2, "time.google.com", sizeof(config.ntp_server_2));
    strlcpy(config.ntp_server_3, "time.cloudflare.com", sizeof(config.ntp_server_3));
    
     // Timezone settings
    strcpy(config.time_config.timezone_name, DEFAULT_TIMEZONE_NAME);  // "Europe/Warsaw"
    config.time_config.automatic_localtime = true;     // По умолчанию используем ezTime
    
    // Вычисляемые значения (будут обновлены автоматически)
    config.time_config.current_offset = DEFAULT_TIMEZONE_OFFSET;  // +1 для Варшавы
    config.time_config.current_dst_active = false;
    
    // Синхронизация
    config.time_config.auto_sync_enabled = true;
    config.time_config.last_ntp_sync = 0;         // Никогда не синхронизировались
    config.time_config.sync_failures = 0;
    
    // Ручная настройка timezone (для опции 100)
    config.time_config.manual_std_offset = 0;
    config.time_config.manual_dst_offset = 0;
    config.time_config.manual_dst_start_month = 0;
    config.time_config.manual_dst_start_week = 0;
    config.time_config.manual_dst_start_dow = 0;
    config.time_config.manual_dst_start_hour = 0;
    config.time_config.manual_dst_end_month = 0;
    config.time_config.manual_dst_end_week = 0;
    config.time_config.manual_dst_end_dow = 0;
    config.time_config.manual_dst_end_hour = 0;

    // Офлайн правила (POSIX)
    config.time_config.tz_posix[0] = '\0';
    config.time_config.tz_posix_zone[0] = '\0';
    config.time_config.tz_posix_updated = 0;
    
    // Дополнительные настройки
    config.time_config.manual_time_set = false;
    
    // [legacy] прежний серийник из настроек — только сохраняем как было, не используется.
    // Заводского «зашитого» серийника больше нет (CRYPTO §4.1: UNIT_SERIAL пишется при производстве).
    strlcpy(config.serial_number, saved_serial, sizeof(config.serial_number));

    // Тип часов и количество разрядов (не сбрасываем)
    if (saved_clock_type <= CLOCK_TYPE_MECH_PEND) {
      config.clock_type = saved_clock_type;
    } else {
      config.clock_type = CLOCK_TYPE_NIXIE;
    }
    if (saved_clock_digits >= 1 && saved_clock_digits <= 6) {
      config.clock_digits = saved_clock_digits;
    } else {
      config.clock_digits = 6;
    }

    if (saved_nix6_output_mode <= NIX6_OUTPUT_REVERSE_INVERT) {
      config.nix6_output_mode = saved_nix6_output_mode;
    } else {
      config.nix6_output_mode = NIX6_OUTPUT_STD;
    }

    config.audio_module_enabled = true;
    config.ir_sensor_enabled = false;
    config.ui_control_mode = UI_CONTROL_ENCODER_BUTTON;

    config.alarm_volume = 50;
    config.chime_volume = 50;
    config.notification_volume = 50;
    config.startup_sound_enabled = true;
    config.soft_transition_ms = 150;
    config.alarm2_volume = 50;
    config.startup_melody = 255;
    config.sound_cfg_rev = 3;
    ledStripDefaults();
    config.chimes_per_hour = 1;
    config.chime_cfg_rev = 2;   // стандартный бой, мелодии 12-часового боя нет
    config.chime_active_start_hour = 0;
    config.chime_active_end_hour = 24;

    config.brightness_control_enabled = false;
    config.brightness_sensor_max = 300;   // лк
    config.brightness_sensor_min = 10;    // лк
    config.display_active_start_hour = 0;
    config.display_active_end_hour = 24;
    config.display_active_start_hour_2 = 0;
    config.display_active_end_hour_2 = 0;
    config.display_holiday_active_start_hour = 0;
    config.display_holiday_active_end_hour = 24;
    config.display_holiday_active_start_hour_2 = 0;
    config.display_holiday_active_end_hour_2 = 0;

    config.light_filter_samples = 8;
    config.light_sensor_resolution_bits = 10;
    
    // Будильники
    config.alarm1 = {0, 0, false, 1, 0x7F, false};
    config.alarm2 = {0, 0, false, 1, 0x7F, false};
    
    saveConfig();
    Console.print("\n[SYSTEM] Установлены настройки по умолчанию\n");
}

void formatBellIntervals(char* out, size_t outSize) {
  const bool two = config.chime_active_start_hour_2 != config.chime_active_end_hour_2;
  if (config.chime_active_start_hour == config.chime_active_end_hour && !two) {
    strlcpy(out, "выкл", outSize);
  } else if (!two) {
    snprintf(out, outSize, "%02u-%02u", config.chime_active_start_hour, config.chime_active_end_hour);
  } else if (config.chime_active_start_hour == config.chime_active_end_hour) {
    snprintf(out, outSize, "%02u-%02u", config.chime_active_start_hour_2, config.chime_active_end_hour_2);
  } else {
    snprintf(out, outSize, "%02u-%02u, %02u-%02u", config.chime_active_start_hour, config.chime_active_end_hour,
             config.chime_active_start_hour_2, config.chime_active_end_hour_2);
  }
}

const char* accessPassword() {
  return config.access_password;
}

bool accessPasswordSet() {
  return config.access_password[0] != '\0';
}

bool setAccessPassword(const char* pw) {
  const size_t n = pw ? strlen(pw) : 0;
  if (n != 0 && (n < 8 || n >= sizeof(config.access_password))) return false;   // WPA2 точки доступа — от 8
  for (size_t i = 0; i < n; ++i) {
    if (pw[i] <= 0x20 || pw[i] >= 0x7F) return false;
  }
  memset(config.access_password, 0, sizeof(config.access_password));
  if (n) memcpy(config.access_password, pw, n);
  saveConfig();
  return true;
}

static volatile bool g_cfgDirty = false;
static volatile uint32_t g_cfgDirtyFirstMs = 0;   // первое несохранённое изменение
static volatile uint32_t g_cfgDirtyLastMs = 0;    // последнее изменение
static constexpr uint32_t kCfgSaveQuietMs = 1000;
static constexpr uint32_t kCfgSaveMaxDelayMs = 120000;

static void saveConfigNow() {
  g_cfgDirty = false;
  beginConfigPreferences(false);
  cfgWriteBoth();
  preferences.end();
}

void saveConfig() {
  const uint32_t now = millis();
  if (!g_cfgDirty) g_cfgDirtyFirstMs = now;
  g_cfgDirtyLastMs = now;
  g_cfgDirty = true;
  platformRefreshCapabilities();   // в памяти настройки уже новые — действуют сразу
}

void configSaveService() {
  if (!g_cfgDirty) return;
  const uint32_t now = millis();
  if (now - g_cfgDirtyLastMs < kCfgSaveQuietMs) return;
  if (audioIsPlaying() && now - g_cfgDirtyFirstMs < kCfgSaveMaxDelayMs) return;
  saveConfigNow();
}

void configFlush() {
  if (g_cfgDirty) saveConfigNow();
}