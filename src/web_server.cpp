#include "console_io.h"
#include "web_server.h"

#include "config.h"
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

#include <WebServer.h>
#include <WiFi.h>
#include <ArduinoJson.h>
#include <esp_system.h>

namespace {

WebServer g_server(80);
String g_sessionToken;          // одна сессия; новая авторизация вытесняет старую
bool g_started = false;

// ---------- доступ
bool authorized() {
#ifndef OTA_PASSWORD
    return true;   // пароль не задан в сборке — доступ без входа (только для разработки)
#else
    if (g_sessionToken.length() == 0 || !g_server.hasHeader("Cookie")) return false;
    const String cookie = g_server.header("Cookie");
    return cookie.indexOf("sid=" + g_sessionToken) >= 0;
#endif
}

bool requireAuth() {
    if (authorized()) return true;
    g_server.send(401, "application/json", "{\"error\":\"auth\"}");
    return false;
}

void handleLogin() {
#ifdef OTA_PASSWORD
    JsonDocument in;
    if (deserializeJson(in, g_server.arg("plain")) || String(in["password"] | "") != OTA_PASSWORD) {
        delay(400);  // замедляем перебор
        g_server.send(403, "application/json", "{\"error\":\"password\"}");
        return;
    }
#endif
    char tok[33];
    for (int i = 0; i < 16; ++i) snprintf(tok + i * 2, 3, "%02x", static_cast<unsigned>(esp_random() & 0xFF));
    g_sessionToken = tok;
    g_server.sendHeader("Set-Cookie", "sid=" + g_sessionToken + "; Path=/; HttpOnly; SameSite=Strict");
    g_server.send(200, "application/json", "{\"ok\":true}");
}

// ---------- страница
void handleIndex() {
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

    JsonArray al = doc["alarms"].to<JsonArray>();
    const AlarmSettings* alarms[2] = {&config.alarm1, &config.alarm2};
    for (const AlarmSettings* a : alarms) {
        JsonObject o = al.add<JsonObject>();
        o["h"] = a->hour; o["m"] = a->minute; o["on"] = a->enabled;
        o["melody"] = a->melody; o["days"] = a->days_mask; o["once"] = a->once;
    }

    JsonObject snd = doc["sound"].to<JsonObject>();
    snd["enabled"] = platformGetCapabilities().sound_enabled;
    snd["alarm"] = config.alarm_volume; snd["bell"] = config.chime_volume; snd["notify"] = config.notification_volume;
    snd["bph"] = config.chimes_per_hour;
    snd["bellFrom"] = config.chime_active_start_hour; snd["bellTo"] = config.chime_active_end_hour;

    JsonObject dsp = doc["display"].to<JsonObject>();
    dsp["fx"] = config.soft_transition_ms;
    dsp["autoBright"] = config.brightness_control_enabled;
    JsonArray wd = dsp["workdays"].to<JsonArray>();
    wd.add(config.display_active_start_hour); wd.add(config.display_active_end_hour);
    wd.add(config.display_active_start_hour_2); wd.add(config.display_active_end_hour_2);
    JsonArray hd = dsp["holidays"].to<JsonArray>();
    hd.add(config.display_holiday_active_start_hour); hd.add(config.display_holiday_active_end_hour);
    hd.add(config.display_holiday_active_start_hour_2); hd.add(config.display_holiday_active_end_hour_2);

    JsonObject net = doc["net"].to<JsonObject>();
    net["connected"] = netIsConnected();
    net["ssid"] = netConnectedSsid();
    net["ip"] = netIpString();
    net["rssi"] = netRssi();
    net["host"] = netHostname();
    net["ap"] = netIsApActive();
    net["apSsid"] = netApSsid();
    net["ssid1"] = config.wifi_ssid;
    net["ssid2"] = config.wifi_ssid_2;
    JsonArray ntp = net["ntp"].to<JsonArray>();
    ntp.add(config.ntp_server_1); ntp.add(config.ntp_server_2); ntp.add(config.ntp_server_3);

    const DeviceIdentity& id = identityGet();
    const VariantBinding* b = platformGetBinding();
    JsonObject dev = doc["device"].to<JsonObject>();
    dev["product"] = id.product_id;
    identityFormatHw(id.hw_revision, buf, sizeof(buf)); dev["hw"] = buf;
    identityFormatMech(id.mech_revision, buf, sizeof(buf)); dev["mech"] = buf;
    dev["pin"] = id.unit_serial;
    dev["profile"] = b ? b->profile : "";
    dev["identity"] = identityStateName(identityState());
    dev["fw"] = FW_VERSION_STR;
    dev["build"] = FW_VERSION_FULL;
    snprintf(buf, sizeof(buf), "%u.%u", (CFG_CONTRACT_VERSION >> 8) & 0xFF, CFG_CONTRACT_VERSION & 0xFF);
    dev["contract"] = buf;
    dev["boots"] = runtimeCounterGetBootCount();
    dev["runSec"] = runtimeCounterGetTotalRunSeconds();
    dev["serviceDate"] = runtimeCounterGetLastServiceDate();
    dev["uptime"] = static_cast<uint32_t>(millis() / 1000);
    dev["heap"] = ESP.getFreeHeap();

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
    // Инженерное меню (в т.ч. запись идентичности) и сброс настроек — только по кабелю (ROADMAP §2)
    String c = cmd; c.toLowerCase(); c.trim();
    // + шаги, которые ждут ввода с клавиатуры терминала (ручная настройка пояса) — из веба повиснут
    return c == "em" || c.startsWith("pin ") || c == "unlock" || c == "default" || c == "100";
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
    if (cmd.length() == 0 || cableOnly(cmd)) {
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

void webInit() {
    const char* headers[] = {"Cookie"};
    g_server.collectHeaders(headers, 1);
    g_server.on("/", HTTP_GET, handleIndex);
    g_server.on("/api/login", HTTP_POST, handleLogin);
    g_server.on("/api/state", HTTP_GET, handleState);
    g_server.on("/api/cmd", HTTP_POST, handleCmd);
    g_server.on("/api/wifi/scan", HTTP_GET, handleScan);
    g_server.onNotFound(handleIndex);   // портал и любые пути — на страницу
    g_server.begin();
    g_started = true;
    Console.printf("\n[WEB] Веб-интерфейс: http://%s.local/ (или IP часов)", netHostname());
}

void webProcess() {
    if (g_started) g_server.handleClient();
}
