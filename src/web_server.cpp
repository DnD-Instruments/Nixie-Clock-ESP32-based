#include "console_io.h"
#include "led_strip.h"
#include "alarm_handler.h"
#include "web_server.h"

#include "config.h"
#include "motion_sensor.h"
#include "hardware.h"
#include "identity.h"
#include "net_manager.h"
#include "platform_profile.h"
#include "runtime_counter.h"
#include "time_utils.h"
#include "version.h"
#include "version_config.h"
#include "command_handler.h"
#include "menu/menu_manager.h"
#include "web_page.h"   // генерируется scripts/embed_web.py из web/index.html
#include "ota_manager.h"
#include "engineering_menu.h"

#include <WebServer.h>
#include <WiFi.h>
#include <ArduinoJson.h>
#include <esp_system.h>
#include <esp_ota_ops.h>
#include <Update.h>
#include <esp_task_wdt.h>
#include <FS.h>
#include "audio_task.h"
#include "light_sensor.h"
#include "lamp_counter.h"
#include "rtc_calibration.h"
#include "display/nixie_6_spi.h"
#include "timezone_manager.h"

namespace {

WebServer g_server(80);

// Защита от перебора паролей (вход, «Сервис», смена пароля): 3 неверных подряд с одного адреса —
// вход с него закрыт на 15 мин. Счёт по адресу, чтобы чужой перебор не запер владельца. Без delay:
// основной цикл не тормозится. Таблица в памяти — после перезагрузки начинается заново.
struct LoginGuard {
    uint32_t ip;
    uint32_t lastMs;
    uint32_t lockFrom;
    uint8_t fails;
    bool locked;
};
constexpr uint8_t kGuardSlots = 8;
constexpr uint8_t kMaxFails = 3;
constexpr uint32_t kLockMs = 15UL * 60UL * 1000UL;
LoginGuard g_login[kGuardSlots] = {};

uint32_t clientIp() { return static_cast<uint32_t>(g_server.client().remoteIP()); }

LoginGuard* guardFor(uint32_t ip, bool create) {
    for (LoginGuard& g : g_login) {
        if ((g.fails || g.locked) && g.ip == ip) return &g;
    }
    if (!create) return nullptr;
    // новая запись: свободная ячейка, иначе самая старая незаблокированная, иначе самая старая
    LoginGuard* pick = nullptr;
    for (LoginGuard& g : g_login) {
        if (!g.fails && !g.locked) { pick = &g; break; }
    }
    if (!pick) {
        for (LoginGuard& g : g_login) {
            if (!g.locked && (!pick || g.lastMs < pick->lastMs)) pick = &g;
        }
    }
    if (!pick) {
        pick = &g_login[0];
        for (LoginGuard& g : g_login) {
            if (g.lockFrom < pick->lockFrom) pick = &g;
        }
    }
    *pick = {};
    pick->ip = ip;
    return pick;
}

// Адрес заблокирован? leftSec — сколько ещё ждать
bool loginLocked(uint32_t& leftSec) {
    LoginGuard* g = guardFor(clientIp(), false);
    if (!g || !g->locked) return false;
    const uint32_t passed = millis() - g->lockFrom;
    if (passed >= kLockMs) {
        *g = {};
        return false;
    }
    leftSec = (kLockMs - passed + 999) / 1000;
    return true;
}

void loginFailed(const char* what) {
    LoginGuard* g = guardFor(clientIp(), true);
    g->lastMs = millis();
    if (++g->fails >= kMaxFails) {
        g->locked = true;
        g->lockFrom = millis();
        g->fails = 0;
        Console.printf("\n[WEB][WARN] %u неверных пароля подряд (%s) с адреса %s — вход с него закрыт на 15 мин",
                       static_cast<unsigned>(kMaxFails), what, g_server.client().remoteIP().toString().c_str());
    }
}

void loginOk() {
    LoginGuard* g = guardFor(clientIp(), false);
    if (g) *g = {};
}

void sendLocked(uint32_t leftSec) {
    char body[64];
    snprintf(body, sizeof(body), "{\"error\":\"locked\",\"wait\":%lu}", static_cast<unsigned long>(leftSec));
    g_server.send(429, "application/json", body);
}
// Сессии входа: несколько сразу (телефон, ПК...), новая вытесняет самую старую. Хранятся в памяти,
// которая переживает программный перезапуск (обновление прошивки, reboot): после обновления
// вход не нужен. После отключения питания — заново.
constexpr uint8_t kSessions = 6;
constexpr uint32_t kSessMagic = 0x53455353;   // "SESS"
struct Sessions {
    uint32_t magic;
    uint32_t next;                  // куда писать следующую (по кругу — вытесняется самая старая)
    char tok[kSessions][33];
};
RTC_NOINIT_ATTR Sessions g_sess;
String g_serviceToken;          // доступ к разделу «Сервис»
bool g_uploadOk = false;
String g_uploadMsg;
size_t g_uploadSize = 0;
File g_sdFile;                 // приём файла на карту
String g_sdPath;

uint32_t g_restartAt = 0;
bool g_started = false;

// ---------- доступ
// Wi-Fi «только для времени»: пока часы подключены к сети ради синхронизации, со стороны сети
// они закрыты — отвечаем только через точку доступа
bool viaClosedSta() {
    return !netStaAccessAllowed() && netIsConnected() && g_server.client().localIP() == WiFi.localIP();
}

bool authorized() {
    if (viaClosedSta()) return false;
    if (!accessPasswordSet()) return true;   // первое включение: пароль ещё не задан
#ifndef OTA_PASSWORD
    return true;   // сборка без паролей — доступ без входа (только для разработки)
#else
    if (g_sess.magic != kSessMagic || !g_server.hasHeader("Cookie")) return false;
    const String cookie = g_server.header("Cookie");
    const int at = cookie.indexOf("sid=");
    if (at < 0) return false;
    const String sid = cookie.substring(at + 4, at + 4 + 32);
    if (sid.length() != 32) return false;
    for (uint8_t i = 0; i < kSessions; ++i)
        if (g_sess.tok[i][0] && sid == g_sess.tok[i]) return true;
    return false;
#endif
}

void sessionsInit() {
    static bool done = false;   // только при старте прошивки
    if (done) return;
    done = true;
    const esp_reset_reason_t r = esp_reset_reason();
    const bool kept = r == ESP_RST_SW || r == ESP_RST_PANIC || r == ESP_RST_INT_WDT || r == ESP_RST_TASK_WDT || r == ESP_RST_WDT;
    if (kept && g_sess.magic == kSessMagic && g_sess.next < 1000000) {
        for (uint8_t i = 0; i < kSessions; ++i) g_sess.tok[i][32] = 0;
        return;
    }
    memset(&g_sess, 0, sizeof(g_sess));
    g_sess.magic = kSessMagic;
}

// Новая сессия: выдать cookie
void newSession() {
    char* tok = g_sess.tok[g_sess.next % kSessions];
    for (int i = 0; i < 16; ++i) snprintf(tok + i * 2, 3, "%02x", static_cast<unsigned>(esp_random() & 0xFF));
    g_sess.next++;
    g_server.sendHeader("Set-Cookie", String("sid=") + tok + "; Path=/; HttpOnly; SameSite=Strict");
}

// Запрос пришёл через точку доступа часов — продлить её работу
void noteApActivity() {
    if (netIsApActive() && g_server.client().localIP() == WiFi.softAPIP()) netApActivity();
}

bool requireAuth() {
    noteApActivity();
    if (authorized()) return true;
    g_server.send(401, "application/json", "{\"error\":\"auth\"}");
    return false;
}

// Куда можно писать с веба: только звуковые каталоги карты, только .wav, без «..»
bool sdPathAllowed(const String& p) {
    if (p.indexOf("..") >= 0 || !p.endsWith(".wav")) return false;
    return p.startsWith("/alarms/") || p.startsWith("/system/") || p.startsWith("/bells/");
}

// Удалить файлы с тем же номером (alarm_3__*.wav), чтобы новый не спорил со старым
void sdRemoveNumbered(const char* dir, const char* prefix, int n) {
    File folder = audioSdFs().open(dir);
    if (!folder || !folder.isDirectory()) return;
    String victims[8];
    int count = 0;
    File f = folder.openNextFile();
    while (f && count < 8) {
        const String name = f.name();
        f.close();
        if (name.startsWith(prefix)) {
            const int num = name.substring(strlen(prefix)).toInt();
            if (num == n) victims[count++] = String(dir) + "/" + name;
        }
        f = folder.openNextFile();
    }
    folder.close();
    for (int i = 0; i < count; ++i) audioSdFs().remove(victims[i]);
}

// Список звуковых файлов на карте
void handleSdList() {
    if (!requireAuth()) return;
    JsonDocument doc;
    doc["ok"] = audioSdReady();
    JsonArray files = doc["files"].to<JsonArray>();
    if (doc["ok"]) {
        doc["totalMb"] = static_cast<uint32_t>(audioSdTotalBytes() / (1024ULL * 1024ULL));
        doc["usedMb"] = static_cast<uint32_t>(audioSdUsedBytes() / (1024ULL * 1024ULL));
        static const char* kDirs[] = {"/bells", "/alarms", "/system"};
        for (const char* dir : kDirs) {
            File folder = audioSdFs().open(dir);
            if (!folder || !folder.isDirectory()) continue;
            File f = folder.openNextFile();
            while (f) {
                if (!f.isDirectory()) {
                    JsonObject o = files.add<JsonObject>();
                    o["path"] = String(dir) + "/" + f.name();
                    o["kb"] = static_cast<uint32_t>(f.size() / 1024);
                }
                f.close();
                f = folder.openNextFile();
            }
            folder.close();
        }
    }
    String s; serializeJson(doc, s);
    g_server.send(200, "application/json", s);
}

void handleSdDelete() {
    if (!requireAuth()) return;
    JsonDocument in;
    deserializeJson(in, g_server.arg("plain"));
    const String p = in["path"] | "";
    const bool ok = sdPathAllowed(p) && audioSdReady() && audioSdFs().remove(p);
    if (ok) Console.printf("\n[WEB][SD] Удалён %s", p.c_str());
    g_server.send(200, "application/json", ok ? "{\"ok\":true}" : "{\"ok\":false,\"out\":\"не удалось удалить\"}");
}

bool serviceOpen() {
    if (config.service_password[0] == '\0') return true;   // пароль не задан — раздел открыт
    if (g_serviceToken.length() == 0 || !g_server.hasHeader("Cookie")) return false;
    return g_server.header("Cookie").indexOf("svc=" + g_serviceToken) >= 0;
}

void handleServiceLogin() {
    if (!requireAuth()) return;
    uint32_t left = 0;
    if (loginLocked(left)) { sendLocked(left); return; }
    JsonDocument in;
    deserializeJson(in, g_server.arg("plain"));
    if (config.service_password[0] != '\0' && String(in["password"] | "") != config.service_password) {
        loginFailed("Сервис");
        g_server.send(403, "application/json", "{\"error\":\"password\"}");
        return;
    }
    loginOk();
    char tok[33];
    for (int i = 0; i < 16; ++i) snprintf(tok + i * 2, 3, "%02x", static_cast<unsigned>(esp_random() & 0xFF));
    g_serviceToken = tok;
    g_server.sendHeader("Set-Cookie", "svc=" + g_serviceToken + "; Path=/; HttpOnly; SameSite=Strict");
    g_server.send(200, "application/json", "{\"ok\":true}");
}

void handleLogin() {
    if (viaClosedSta()) { g_server.send(403, "text/plain", "closed"); return; }
    noteApActivity();
#ifdef OTA_PASSWORD
    JsonDocument in;
    if (!accessPasswordSet()) { g_server.send(200, "application/json", "{\"ok\":true}"); return; }
    uint32_t left = 0;
    if (loginLocked(left)) { sendLocked(left); return; }
    if (deserializeJson(in, g_server.arg("plain")) || String(in["password"] | "") != accessPassword()) {
        loginFailed("вход");
        g_server.send(403, "application/json", "{\"error\":\"password\"}");
        return;
    }
    loginOk();
#endif
    newSession();
    g_server.send(200, "application/json", "{\"ok\":true}");
}

// ---------- страница
void handleIndex() {
    if (viaClosedSta()) { g_server.send(403, "text/plain", "closed"); return; }
    noteApActivity();
    // Портал точки доступа: запросы на чужие имена (проверка соединения телефона) — на часы
    if (netIsApActive()) {
        const String host = g_server.hostHeader();
        const String apIp = netApIpString();
        if (host.length() && host != apIp && host != netIpString() && host.indexOf(netHostname()) < 0) {
            g_server.sendHeader("Location", "http://" + apIp + "/", true);
            g_server.send(302, "text/plain", "");
            return;
        }
    }
    g_server.sendHeader("Content-Encoding", "gzip");
    g_server.sendHeader("Cache-Control", "no-cache");
    g_server.send_P(200, "text/html; charset=utf-8", reinterpret_cast<const char*>(WEB_INDEX_GZ), WEB_INDEX_GZ_LEN);
}

// ---------- состояние
void fmtHms(char* out, size_t n, const tm& t) { snprintf(out, n, "%02d:%02d:%02d", t.tm_hour, t.tm_min, t.tm_sec); }

void handleState() {
    if (!requireAuth()) return;
    JsonDocument doc;

    const time_t utc = getCurrentUTCTime();
    const time_t loc = utcToLocal(utc);
    tm tu{}, tl{};
    gmtime_r(&utc, &tu);
    gmtime_r(&loc, &tl);
    char buf[32];
    JsonObject t = doc["time"].to<JsonObject>();
    fmtHms(buf, sizeof(buf), tl); t["local"] = buf;
    fmtHms(buf, sizeof(buf), tu); t["utc"] = buf;
    snprintf(buf, sizeof(buf), "%02d.%02d.%04d", tl.tm_mday, tl.tm_mon + 1, tl.tm_year + 1900); t["date"] = buf;
    t["wday"] = tl.tm_wday;
    t["epoch"] = static_cast<uint32_t>(utc);
    t["tz"] = config.time_config.timezone_name;
    t["offset"] = config.time_config.current_offset;
    t["dst"] = config.time_config.current_dst_active;
    t["source"] = (currentTimeSource == EXTERNAL_DS3231) ? "DS3231" : "ESP32";
    t["ds3231"] = ds3231_available;
    t["lastSync"] = config.time_config.last_ntp_sync;
    t["autoSync"] = config.time_config.auto_sync_enabled;
    t["autoTz"] = config.time_config.automatic_localtime;
    t["syncing"] = isSyncInProgress();
    t["manual"] = strcmp(config.time_config.timezone_name, "MANUAL") == 0;
    t["mStd"] = config.time_config.manual_std_offset;
    t["mDst"] = config.time_config.manual_dst_offset;
    {   // ручные правила DST: начало (месяц, неделя 1-4/5 — последняя, день 0 — вс, час) и конец
        const auto& c = config.time_config;
        JsonArray mr = t["mRules"].to<JsonArray>();
        for (uint8_t v : {c.manual_dst_start_month, c.manual_dst_start_week, c.manual_dst_start_dow, c.manual_dst_start_hour,
                          c.manual_dst_end_month, c.manual_dst_end_week, c.manual_dst_end_dow, c.manual_dst_end_hour}) mr.add(v);
    }
    // правила DST: rules.online — действуют правила из интернета (отличаются от таблицы), at — когда
    // сохранены; checked — последняя сверка после включения (0 — не было), match — совпали с таблицей
    JsonObject ru = t["rules"].to<JsonObject>();
    const bool online = config.time_config.tz_posix[0] && strcmp(config.time_config.tz_posix_zone, config.time_config.timezone_name) == 0;
    ru["online"] = online;
    ru["at"] = online ? config.time_config.tz_posix_updated : 0;
    ru["checked"] = tzRulesCheckedAt();
    ru["match"] = tzRulesMatch();

    JsonArray al = doc["alarms"].to<JsonArray>();
    const AlarmSettings* alarms[2] = {&config.alarm1, &config.alarm2};
    for (const AlarmSettings* a : alarms) {
        JsonObject o = al.add<JsonObject>();
        o["h"] = a->hour; o["m"] = a->minute; o["on"] = a->enabled;
        o["melody"] = a->melody; o["days"] = a->days_mask; o["once"] = a->once;
        o["vol"] = (a == &config.alarm1) ? config.alarm_volume : config.alarm2_volume;
        o["ramp"] = (config.alarm_ramp_mask & ((a == &config.alarm1) ? 0x01 : 0x02)) != 0;
    }

    JsonObject snd = doc["sound"].to<JsonObject>();
    snd["enabled"] = platformGetCapabilities().sound_enabled;
    snd["alarm"] = config.alarm_volume; snd["bell"] = config.chime_volume; snd["notify"] = config.notification_volume;
    snd["bph"] = config.chimes_per_hour;
    snd["bhour"] = config.chime_hour;    // 0 — стандартный удар, N — /bells/hour_N
    snd["bq"] = config.chime_quarter;    // 0 — стандартная четверть, N — /bells/quarter_N
    snd["noon"] = config.noon_melody;    // 0 — нет (12 ударов), N — /bells/noon_N
    snd["bellFrom"] = config.chime_active_start_hour; snd["bellTo"] = config.chime_active_end_hour;
    snd["bellFrom2"] = config.chime_active_start_hour_2; snd["bellTo2"] = config.chime_active_end_hour_2;
    snd["startup"] = config.startup_sound_enabled;
    snd["greet"] = config.startup_melody;   // 0 — нет, 255 — стандартное, N — /system/system_N

    doc["time"]["h12"] = config.time_12h != 0;
    doc["time"]["approx"] = timeIsApproximate();   // нет RTC и сети: время — оценка

    JsonObject dsp = doc["display"].to<JsonObject>();
    dsp["fx"] = config.soft_transition_ms;
    {
        bool schedOn = true, userWake = false;
        displaySleepState(schedOn, userWake);
        dsp["schedOn"] = schedOn;    // по расписанию лампы сейчас горят
        dsp["userWake"] = userWake;  // разбужены пользователем до следующего интервала
        dsp["lit"] = displayLampsOn();
        dsp["alarmLit"] = alarmWantsLamps();   // горят из-за будильника
        dsp["preview"] = displayPreviewOn();   // горят 5 с: настройка подсветки
        dsp["toSleep"] = displayGoingToSleep();   // уход в сон: антиотравление, затухание
        dsp["vac"] = vacationActive();           // режим отпуска
        dsp["pirOk"] = motionAvailable();         // датчик движения есть (нога свободна)
        dsp["pir"] = motionNow();                 // сейчас движение
        dsp["pirN"] = motionCount();              // срабатываний после включения
        dsp["pirMin"] = config.motion_minutes;    // 0 — выкл; 255 — до следующего интервала
        dsp["pirLeft"] = displayMotionSecondsLeft();   // лампы горят по движению ещё N с; -1 — не по движению
        dsp["boot"] = displayBootShow();          // включили в часы сна: 5 с показа, затем затухание
    }
    dsp["autoBright"] = config.brightness_control_enabled;
    dsp["bright"] = (nixie6GetBrightnessPermille() + 5) / 10;   // текущая яркость ламп, %
    dsp["brMax"] = config.brightness_sensor_max;
    dsp["brMin"] = config.brightness_sensor_min;
    dsp["ledOn"] = config.led_on != 0;
    dsp["ledBr"] = config.led_brightness;                        // уставка, % при лампах на 100%
    dsp["ledNow"] = (ledStripEffectivePermille() + 5) / 10;      // фактическая яркость ленты, %
    dsp["ledAuto"] = config.led_gradient != 0;
    snprintf(buf, sizeof(buf), "#%02x%02x%02x", config.led_color[0], config.led_color[1], config.led_color[2]);
    dsp["ledColor"] = buf;
    dsp["ledCount"] = ledStripCount();
    JsonArray wd = dsp["workdays"].to<JsonArray>();
    wd.add(config.display_active_start_hour); wd.add(config.display_active_end_hour);
    wd.add(config.display_active_start_hour_2); wd.add(config.display_active_end_hour_2);
    JsonArray hd = dsp["holidays"].to<JsonArray>();
    hd.add(config.display_holiday_active_start_hour); hd.add(config.display_holiday_active_end_hour);
    hd.add(config.display_holiday_active_start_hour_2); hd.add(config.display_holiday_active_end_hour_2);

    JsonObject net = doc["net"].to<JsonObject>();
    net["connected"] = netIsConnected();
    net["mode"] = netWifiMode();            // 0 — подключаться, 1 — только для времени, 2 — выключен
    net["win"] = netTimeWindowActive();     // режим 1: сейчас подключены ради синхронизации
    net["ssid"] = netConnectedSsid();
    net["ip"] = netIpString();
    net["rssi"] = netRssi();
    net["host"] = netHostname();
    net["ap"] = netIsApActive();
    net["apSsid"] = netApSsid();
    net["apMin"] = config.ap_minutes;
    net["apLeft"] = netApSecondsLeft();
    net["ssid1"] = config.wifi_ssid;
    net["ssid2"] = config.wifi_ssid_2;
    JsonArray ntp = net["ntp"].to<JsonArray>();
    ntp.add(config.ntp_server_1); ntp.add(config.ntp_server_2); ntp.add(config.ntp_server_3);

    const DeviceIdentity& id = identityGet();
    const VariantBinding* b = platformGetBinding();
    JsonObject dev = doc["device"].to<JsonObject>();
    dev["product"] = id.product_id;
    dev["productName"] = platformProductName(id.product_id) ? platformProductName(id.product_id) : "";
    identityFormatHw(id.hw_revision, buf, sizeof(buf)); dev["hw"] = buf;
    identityFormatMech(id.mech_revision, buf, sizeof(buf)); dev["mech"] = buf;
    dev["pin"] = id.unit_serial;
    dev["profile"] = b ? b->profile : "";
    dev["identity"] = identityStateName(identityState());
    dev["provisioned"] = identityState() != IDENTITY_UNPROVISIONED;
    dev["needPass"] = !accessPasswordSet();   // первое включение: попросить придумать пароль   // записана ли (однократный ввод из веба)
    dev["fw"] = FW_VERSION_STR;
    dev["build"] = FW_VERSION_FULL;
    snprintf(buf, sizeof(buf), "%u.%u", (CFG_CONTRACT_VERSION >> 8) & 0xFF, CFG_CONTRACT_VERSION & 0xFF);
    dev["contract"] = buf;
    dev["boots"] = runtimeCounterGetBootCount();
    dev["runSec"] = runtimeCounterGetTotalRunSeconds();
    dev["serviceDate"] = runtimeCounterGetLastServiceDate();
    dev["lampHours"] = lampCounterHours();        // наработка ламп, приведённая к 100% яркости
    dev["lampDate"] = lampCounterResetDate();     // дата замены ламп, YYYYMMDD
    dev["aging"] = rtcCalAging();                  // поправка хода DS3231 (0,1 ppm на единицу)
    dev["agingPpm"] = rtcCalLastPpm();             // последняя оценка ухода, ppm (+ спешат)
    dev["agingEval"] = static_cast<uint32_t>(rtcCalLastEval());
    dev["agingBase"] = static_cast<uint32_t>(rtcCalBase());
    dev["dsBad"] = timeDs3231BadReads();          // отброшенные чтения DS3231
    dev["uptime"] = static_cast<uint32_t>(millis() / 1000);
    dev["heap"] = ESP.getFreeHeap();
    dev["tEsp"] = getESP32Temperature();
    dev["tRtc"] = getDS3231Temperature();
    const esp_partition_t* run = esp_ota_get_running_partition();
    dev["part"] = run ? run->label : "";
    dev["modules"] = !platformGetBinding() || platformGetBinding()->modules_configurable;
    dev["audioMod"] = config.audio_module_enabled;
    dev["irMod"] = config.ir_sensor_enabled;
    dev["lightMod"] = config.light_sensor_module != 0;
    dev["ledMod"] = config.led_module != 0;
    dev["lightOk"] = lightSensorPresent();   // датчик найден и отвечает
    {
        float lux = 0;
        if (lightSensorLux(lux)) dev["lux"] = lux;
    }
    dev["ui"] = static_cast<int>(config.ui_control_mode);
    doc["serviceLocked"] = config.service_password[0] != '\0';
    doc["serviceOpen"] = serviceOpen();

    String out;
    serializeJson(doc, out);
    g_server.send(200, "application/json", out);
}

// ---------- команда терминала
MenuState menuFromName(const String& n, bool& ok) {
    ok = true;
    if (n == "time") return MENU_TIME;
    if (n == "alarms") return MENU_ALARMS;
    if (n == "wifi") return MENU_WIFI;
    if (n == "display") return MENU_DISPLAY;
    if (n == "info") return MENU_INFO;
    if (n == "main") return MENU_MAIN;
    ok = n.length() == 0;
    return MENU_MAIN;
}

bool cableOnly(const String& cmd) {
    // Инженерное меню (в т.ч. запись идентичности) и сброс настроек — только по кабелю (docs/WEB_UI.md)
    String c = cmd; c.toLowerCase(); c.trim();
    // + шаги, которые ждут ввода с клавиатуры терминала (ручная настройка пояса) — из веба повиснут
    return c == "em" || c.startsWith("pin ") || c == "unlock" || c == "default" || c == "100" ||
           c.startsWith("svc pass") || c == "svc counters reset" ||
           c.startsWith("net pass");   // пароль по кабелю — без старого (физический доступ); в вебе — со старым   // моточасы обнуляются только по кабелю
}

void handleCmd() {
    if (!requireAuth()) return;
    JsonDocument in;
    if (deserializeJson(in, g_server.arg("plain"))) {
        g_server.send(400, "application/json", "{\"error\":\"json\"}");
        return;
    }
    String cmd = in["cmd"] | "";
    String menu = in["menu"] | "";
    cmd.trim();
    JsonDocument out;
    String lc = cmd; lc.toLowerCase();
    if (lc.startsWith("svc ") && !serviceOpen()) {
        out["ok"] = false;
        out["out"] = "ERR нужен пароль раздела «Сервис»";
    } else if (cmd.length() == 0 || cableOnly(cmd)) {
        out["ok"] = false;
        out["out"] = "ERR UNSUPPORTED " + cmd + " (только по кабелю)";
    } else {
        bool ok = false;
        const MenuState target = menuFromName(menu, ok);
        // Действие из веба — то же, что в терминале: выполняем в контексте нужного меню,
        // вывод перехватываем и дублируем в консоль с пометкой [WEB].
        Console.printf("\n[WEB] > %s%s%s\n", menu.length() ? menu.c_str() : "", menu.length() ? ": " : "", cmd.c_str());
        const bool prevIn = inMenuMode;
        const MenuState prevState = currentMenuState;
        if (menu.length() && ok) {
            inMenuMode = true;
            currentMenuState = target;
        }
        Console.startCapture();
        handleCommand(cmd);
        String text = Console.stopCapture();
        if (menu.length() && ok) {
            inMenuMode = prevIn;
            currentMenuState = prevState;
        }
        out["ok"] = text.indexOf("ERR") < 0 && text.indexOf("Неизвестная команда") < 0;
        out["out"] = text;
    }
    String s;
    serializeJson(out, s);
    g_server.send(200, "application/json", s);
}

// ---------- сканирование сетей
void handleScan() {
    if (!requireAuth()) return;
    const int n = WiFi.scanNetworks(false, true);
    JsonDocument doc;
    JsonArray arr = doc.to<JsonArray>();
    for (int i = 0; i < n && arr.size() < 50; ++i) {
        const String ssid = WiFi.SSID(i);
        if (ssid.length() == 0) continue;
        bool dup = false;
        for (JsonObject o : arr) { if (ssid == (const char*)o["ssid"]) { dup = true; break; } }
        if (dup) continue;
        JsonObject o = arr.add<JsonObject>();
        o["ssid"] = ssid;
        o["rssi"] = WiFi.RSSI(i);
        o["open"] = WiFi.encryptionType(i) == WIFI_AUTH_OPEN;
    }
    WiFi.scanDelete();
    String s;
    serializeJson(doc, s);
    g_server.send(200, "application/json", s);
}

}  // namespace

// Смена пароля доступа из веба: нужен текущий пароль
void handlePassword() {
    if (!requireAuth()) return;
    JsonDocument in;
    deserializeJson(in, g_server.arg("plain"));
    const String oldPw = in["old"] | "";
    const String newPw = in["new"] | "";
    JsonDocument out;
    const bool firstRun = !accessPasswordSet();
    uint32_t left = 0;
    if (!firstRun && loginLocked(left)) {
        char msg[96];
        snprintf(msg, sizeof(msg), "Слишком много неверных паролей — повторите через %lu мин",
                 static_cast<unsigned long>((left + 59) / 60));
        out["ok"] = false; out["out"] = msg;
    } else if (!firstRun && oldPw != accessPassword()) {
        loginFailed("смена пароля");
        out["ok"] = false; out["out"] = "Текущий пароль неверный";
    } else if (newPw.length() == 0 || !setAccessPassword(newPw.c_str())) {
        out["ok"] = false; out["out"] = "Новый пароль: 8–32 символа, латиница, цифры и знаки, без пробелов";
    } else {
        otaApplyPassword();
        if (firstRun) {   // сразу входим с новым паролем
            newSession();
        }
        out["ok"] = true;
        out["out"] = firstRun ? "Пароль задан" : "Пароль изменён: веб и обновление по сети — сразу, точка доступа часов — при следующем включении";
        Console.println(firstRun ? "\n[WEB] Пароль доступа задан (первое включение)" : "\n[WEB] Пароль доступа изменён");
    }
    String s; serializeJson(out, s);
    g_server.send(200, "application/json", s);
}

void webRequestRestart(uint32_t delayMs) {
    g_restartAt = millis() + delayMs;
}

void webInit() {
    const char* headers[] = {"Cookie"};
    g_server.collectHeaders(headers, 1);
    g_server.on("/", HTTP_GET, handleIndex);
    g_server.on("/api/login", HTTP_POST, handleLogin);
    g_server.on("/api/state", HTTP_GET, handleState);
    // Лёгкий опрос датчика движения для точки-индикатора в «Активности дисплея»
    g_server.on("/api/pir", HTTP_GET, []() {
        if (!requireAuth()) return;
        g_server.send(200, "application/json", motionNow() ? "{\"pir\":true}" : "{\"pir\":false}");
    });
    g_server.on("/api/cmd", HTTP_POST, handleCmd);
    g_server.on("/api/wifi/scan", HTTP_GET, handleScan);
    g_server.on("/api/service/login", HTTP_POST, handleServiceLogin);
    // Обновление прошивки через браузер: поток в свободный OTA-раздел, затем та же проверка
    // образа, что у сетевой OTA (изделие, плата, версия не ниже текущей)
    g_server.on("/api/update", HTTP_POST, []() {
        if (!authorized()) { g_server.send(401, "application/json", "{\"error\":\"auth\"}"); return; }
        JsonDocument out;
        out["ok"] = g_uploadOk;
        out["out"] = g_uploadMsg;
        String s; serializeJson(out, s);
        g_server.send(200, "application/json", s);
        if (g_uploadOk) g_restartAt = millis() + 1500;
    }, []() {
        HTTPUpload& up = g_server.upload();
        if (up.status == UPLOAD_FILE_START) {
            g_uploadOk = false;
            g_uploadSize = 0;
            if (!authorized()) { g_uploadMsg = "нет доступа"; return; }
            Console.printf("\n[WEB] Загрузка прошивки: %s", up.filename.c_str());
            if (!Update.begin(UPDATE_SIZE_UNKNOWN, U_FLASH)) { g_uploadMsg = Update.errorString(); return; }
            g_uploadMsg = "приём";
        } else if (up.status == UPLOAD_FILE_WRITE) {
            esp_task_wdt_reset();   // большой файл принимается за один проход loop()
            if (Update.isRunning() && Update.write(up.buf, up.currentSize) != up.currentSize) g_uploadMsg = Update.errorString();
            g_uploadSize += up.currentSize;
        } else if (up.status == UPLOAD_FILE_END) {
            if (!Update.isRunning()) return;
            if (!Update.end(true)) { g_uploadMsg = Update.errorString(); return; }
            Console.startCapture(2048);
            const bool ok = otaVerifyUploadedImage(g_uploadSize);
            String why = Console.stopCapture();
            why.trim();
            g_uploadOk = ok;
            g_uploadMsg = ok ? String("Образ принят, перезагрузка…") : (why.length() ? why : String("Образ отклонён"));
        } else if (up.status == UPLOAD_FILE_ABORTED) {
            Update.abort();
            g_uploadMsg = "загрузка прервана";
        }
    });
    // Менеджер файлов: звук на карту (браузер уже перегнал его в WAV PCM16)
    g_server.on("/api/password", HTTP_POST, handlePassword);
    g_server.on("/api/sd/list", HTTP_GET, handleSdList);
    g_server.on("/api/sd/delete", HTTP_POST, handleSdDelete);
    g_server.on("/api/sd/upload", HTTP_POST, []() {
        if (!authorized()) { g_server.send(401, "application/json", "{\"error\":\"auth\"}"); return; }
        JsonDocument out;
        out["ok"] = g_uploadOk;
        out["out"] = g_uploadMsg;
        String s; serializeJson(out, s);
        g_server.send(200, "application/json", s);
    }, []() {
        HTTPUpload& up = g_server.upload();
        if (up.status == UPLOAD_FILE_START) {
            g_uploadOk = false;
            g_uploadSize = 0;
            g_sdPath = g_server.arg("path");
            if (!authorized()) { g_uploadMsg = "нет доступа"; return; }
            if (!sdPathAllowed(g_sdPath)) { g_uploadMsg = "недопустимый путь " + g_sdPath; return; }
            if (!audioSdReady()) { g_uploadMsg = "карта не смонтирована"; return; }
            audioStopPlayback();   // поток с карты и запись не должны идти одновременно
            const String dir = g_sdPath.substring(0, g_sdPath.lastIndexOf('/'));
            if (!audioSdFs().exists(dir)) audioSdFs().mkdir(dir);
            const int n = g_server.arg("num").toInt();
            if (n > 0 && dir == "/alarms") sdRemoveNumbered("/alarms", "alarm_", n);
            if (n > 0 && dir == "/system") sdRemoveNumbered("/system", "system_", n);
            if (n > 0 && dir == "/bells") {   // hour_N / quarter_N / noon_N: заменить файл того же вида и номера
                const String name = g_sdPath.substring(dir.length() + 1);
                for (const char* pre : {"hour_", "quarter_", "noon_"}) {
                    if (name.startsWith(pre)) sdRemoveNumbered("/bells", pre, n);
                }
            }
            if (audioSdFs().exists(g_sdPath)) audioSdFs().remove(g_sdPath);
            g_sdFile = audioSdFs().open(g_sdPath, FILE_WRITE);
            g_uploadMsg = g_sdFile ? "приём" : "не удалось создать файл";
            Console.printf("\n[WEB][SD] Загрузка %s", g_sdPath.c_str());
        } else if (up.status == UPLOAD_FILE_WRITE) {
            esp_task_wdt_reset();   // большой файл принимается за один проход loop()
            // Короткая запись (сбой линии на макете) — дописываем остаток, до 3 попыток
            if (g_sdFile) {
                size_t done = 0;
                for (int attempt = 0; attempt < 4 && done < up.currentSize; ++attempt) {
                    if (attempt) delay(5);
                    done += g_sdFile.write(up.buf + done, up.currentSize - done);
                }
                if (done != up.currentSize) {
                    g_uploadMsg = "ошибка записи на карту";
                    g_sdFile.close();
                    audioSdFs().remove(g_sdPath);   // недописанный файл не оставляем
                    Console.printf("\n[WEB][SD] Сбой записи %s на %u КБ", g_sdPath.c_str(), static_cast<unsigned>(g_uploadSize / 1024));
                }
            }
            g_uploadSize += up.currentSize;
        } else if (up.status == UPLOAD_FILE_END) {
            if (!g_sdFile) return;
            g_sdFile.close();
            g_uploadOk = true;
            g_uploadMsg = "Записано: " + g_sdPath + " (" + String(static_cast<unsigned>(g_uploadSize / 1024)) + " КБ)";
            Console.printf("\n[WEB][SD] %s", g_uploadMsg.c_str());
        } else if (up.status == UPLOAD_FILE_ABORTED) {
            if (g_sdFile) { g_sdFile.close(); audioSdFs().remove(g_sdPath); }
            g_uploadMsg = "загрузка прервана";
        }
    });
    g_server.onNotFound(handleIndex);   // портал и любые пути — на страницу
    sessionsInit();
    g_server.begin();
    g_started = true;
    Console.printf("\n[WEB] Веб-интерфейс: http://%s.local/ (или IP часов)", netHostname());
}

void webProcess() {
    if (g_started) g_server.handleClient();
    if (g_restartAt != 0 && static_cast<int32_t>(millis() - g_restartAt) >= 0) {
        Console.print("\n[WEB] Перезагрузка в новую прошивку");
        configFlush();
        (void)runtimeCounterSaveNow();
        delay(200);
        otaConfirmIfPending();   // плановая перезагрузка: эта прошивка рабочая
        ESP.restart();
    }
}
