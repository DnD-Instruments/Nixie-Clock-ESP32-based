#include "console_io.h"
#include "net_manager.h"

#include "config.h"
#include "identity.h"
#include "time_utils.h"
#include "diag.h"

#include <WiFi.h>
#include <DNSServer.h>
#include <ESPmDNS.h>

namespace {

enum class NetState : uint8_t {
    NoNetworks,    // сети не заданы — работает только точка доступа
    Connecting,    // идёт попытка подключения к слоту g_slot
    Connected,
    RetryWait,     // обе сети не ответили — ждём и пробуем снова (паузы растут)
    Stopped        // пароль не подходит к обеим сетям два круга подряд — не пробуем до смены настроек
};

constexpr uint32_t kConnectTimeoutMs = 15000;
// Повтор после неудачного круга (обе сети): 1, 2, 5, 10 мин, дальше раз в 30 мин. Совсем не бросаем:
// после отключения света роутер поднимается дольше часов. Неверный пароль — бросаем после двух кругов.
constexpr uint32_t kRetryMs[] = {60000, 120000, 300000, 600000, 1800000};
constexpr uint8_t kAuthStopRounds = 2;
uint8_t g_failRounds = 0;
uint8_t g_authFailRounds = 0;
bool g_roundAuthOnly = true;   // в этом круге все отказы — неверный пароль

NetState g_state = NetState::NoNetworks;
uint8_t g_slot = 1;
uint8_t g_firstSlot = 1;
uint32_t g_deadline = 0;
bool g_reportResult = false;     // печатать результат (после смены сети пользователем)
volatile uint8_t g_lastReason = 0;
bool g_apActive = false;
uint32_t g_apLastAct = 0;       // последнее действие через точку доступа (или её включение)
bool g_mdnsStarted = false;
DNSServer g_dns;
char g_hostname[24] = "nixie";
char g_apSsid[32] = "Nixie";
uint32_t g_reconnectAt = 0;     // отложенное переподключение (чтобы веб успел отправить ответ)
uint8_t g_reconnectSlot = 1;

// Режим работы Wi-Fi (config.wifi_mode): действующий — g_mode, новый применяется с задержкой
uint8_t g_mode = 0;
uint32_t g_modeApplyAt = 0;
// «Только для времени»: окно подключения на одну синхронизацию
constexpr uint32_t kTimeWindowMs = 90000;
bool g_win = false;
uint32_t g_winUntil = 0;
bool g_winForce = false;
bool g_winSyncStarted = false;
// «Подключаться к сети»: синхронизация запрошена до подключения — выполнить, как только подключимся
bool g_syncPending = false;
bool g_syncPendingForce = false;

const char* slotSsid(uint8_t slot) { return slot == 1 ? config.wifi_ssid : config.wifi_ssid_2; }
const char* slotPass(uint8_t slot) { return slot == 1 ? config.wifi_pass : config.wifi_pass_2; }
bool slotConfigured(uint8_t slot) { return slotSsid(slot)[0] != '\0'; }
bool anyConfigured() { return slotConfigured(1) || slotConfigured(2); }

const char* reasonText(uint8_t reason) {
    switch (reason) {
        case WIFI_REASON_NO_AP_FOUND: return "сеть не найдена (вне зоны или неверный SSID)";
        case WIFI_REASON_AUTH_FAIL:
        case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
        case WIFI_REASON_HANDSHAKE_TIMEOUT:
        case WIFI_REASON_802_1X_AUTH_FAILED: return "неверный пароль";
        case WIFI_REASON_ASSOC_FAIL:
        case WIFI_REASON_AUTH_EXPIRE: return "точка доступа не приняла подключение";
        case 0: return "нет ответа за отведённое время";
        default: return "ошибка подключения";
    }
}

bool reasonIsAuth(uint8_t r) {
    return r == WIFI_REASON_AUTH_FAIL || r == WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT ||
           r == WIFI_REASON_HANDSHAKE_TIMEOUT || r == WIFI_REASON_802_1X_AUTH_FAILED;
}

bool reasonIsFinal(uint8_t r) {
    return r == WIFI_REASON_NO_AP_FOUND || r == WIFI_REASON_AUTH_FAIL ||
           r == WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT || r == WIFI_REASON_HANDSHAKE_TIMEOUT;
}

void onWifiEvent(WiFiEvent_t event, WiFiEventInfo_t info) {
    if (event == ARDUINO_EVENT_WIFI_STA_DISCONNECTED) {
        g_lastReason = info.wifi_sta_disconnected.reason;
    } else if (event == ARDUINO_EVENT_WIFI_AP_STACONNECTED) {
        g_apLastAct = millis();   // к точке доступа подключились — тоже действие
    }
}

// Радио включено ровно настолько, насколько нужно: клиент Wi-Fi — в режиме «подключаться»
// или на время окна синхронизации, точка доступа — пока открыта. Иначе радио выключено.
// Сетей нет — клиенту Wi-Fi не к чему подключаться, радио держит только точка доступа.
bool staWanted() { return (g_mode == 0 && anyConfigured()) || (g_mode == 1 && g_win); }

void applyRadio() {
    if (WiFi.scanComplete() == WIFI_SCAN_RUNNING) return;   // идёт поиск сетей — радио не трогаем
    const bool sta = staWanted();
    const wifi_mode_t want = g_apActive ? (sta ? WIFI_AP_STA : WIFI_AP) : (sta ? WIFI_STA : WIFI_OFF);
    if (WiFi.getMode() != want) WiFi.mode(want);
}

void startAp() {
    if (g_apActive) return;
    WiFi.mode(staWanted() ? WIFI_AP_STA : WIFI_AP);
    // Пароль доступа задан — точка доступа с ним; первое включение — открытая (WPA2 требует от 8 символов)
    const bool ok = accessPasswordSet() ? WiFi.softAP(g_apSsid, accessPassword()) : WiFi.softAP(g_apSsid);
    if (!ok) {
        Console.print("\n[NET][ERR] Не удалось поднять точку доступа");
        return;
    }
    g_dns.setErrorReplyCode(DNSReplyCode::NoError);
    g_dns.start(53, "*", WiFi.softAPIP());   // портал: любое имя -> часы
    g_apActive = true;
    g_apLastAct = millis();
    Console.printf("\n[NET] Точка доступа %s, адрес http://%s/", g_apSsid, WiFi.softAPIP().toString().c_str());
}

void stopAp() {
    if (!g_apActive) return;
    g_dns.stop();
    WiFi.softAPdisconnect(true);
    g_apActive = false;
    applyRadio();
    Console.printf("\n[NET] Точка доступа выключена: %u мин без действий через неё", static_cast<unsigned>(config.ap_minutes));
}

void startMdns() {
    if (g_mdnsStarted || g_mode != 0) return;   // имя .local — только когда часы открыты в сети
    if (MDNS.begin(g_hostname)) {
        MDNS.addService("http", "tcp", 80);
        g_mdnsStarted = true;
    }
}

void beginSlot(uint8_t slot) {
    g_slot = slot;
    applyRadio();   // клиент Wi-Fi мог быть выключен (сетей не было)
    g_lastReason = 0;
    WiFi.disconnect(false, false);
    delay(20);
    WiFi.begin(slotSsid(slot), slotPass(slot));
    g_deadline = millis() + kConnectTimeoutMs;
    g_state = NetState::Connecting;
    Console.printf("\n[NET] Подключение к сети %u: %s", static_cast<unsigned>(slot), slotSsid(slot));
}

void stopSta() {
    if (WiFi.getMode() & WIFI_MODE_STA) WiFi.disconnect(false, false);
    g_state = NetState::NoNetworks;
}

void closeTimeWindow(const char* why) {
    if (!g_win) return;
    g_win = false;
    stopSta();
    applyRadio();
    Console.printf("\n[NET] Wi-Fi выключен до следующей синхронизации (%s)", why);
}

void openTimeWindow(bool force) {
    if (!anyConfigured()) {
        Console.print("\n[NET] Синхронизация: сети Wi-Fi не заданы");
        return;
    }
    if (g_win) return;
    g_win = true;
    g_winForce = force;
    g_winSyncStarted = false;
    g_winUntil = millis() + kTimeWindowMs;
    applyRadio();
    Console.print("\n[NET] Wi-Fi включён на время синхронизации");
    g_firstSlot = slotConfigured(1) ? 1 : 2;
    beginSlot(g_firstSlot);
}

void applyMode(uint8_t m) {
    const uint8_t old = g_mode;
    g_mode = m;
    if (m != 0 && g_mdnsStarted) { MDNS.end(); g_mdnsStarted = false; }
    if (m != 1) g_win = false;
    if (m != 0) {
        stopSta();
        g_syncPending = false;
    } else if (old != 0) {
        g_state = NetState::NoNetworks;   // автомат сам начнёт подключение
    }
    applyRadio();
    static const char* const names[] = {"подключаться к сети", "только для синхронизации времени", "выключен"};
    Console.printf("\n[NET] Работа Wi-Fi: %s", names[m]);
}

// следующий слот после неудачи; false — слоты исчерпаны
bool nextSlot() {
    const uint8_t other = (g_slot == 1) ? 2 : 1;
    if (other != g_firstSlot && slotConfigured(other)) {
        beginSlot(other);
        return true;
    }
    return false;
}

}  // namespace

void netInit() {
    // Имена из MAC: nixie-3f2a.local и точка доступа Nixie-801-3F2A
    // Имена из PIN (SERIAL_NUMBERS §2: PPP M C E S Y Mo D N[-opt]): дата производства и номер
    // в этот день, перед ними код изделия — у каждых часов свои: точка доступа Nixie-801-6C11,
    // адрес nixie-801-6c11.local. PIN не записан (макет) — код изделия и два байта MAC: Nixie-801-331C.
    char tag[20] = "";
    const char* pin = identityGet().unit_serial;
    size_t n = 0;
    while (n < UNIT_SERIAL_SIZE && pin[n] && pin[n] != '-') ++n;
    if (n >= 11 && n - 7 + 4 < sizeof(tag)) {
        memcpy(tag, pin, 3);           // PPP — код изделия
        tag[3] = '-';
        memcpy(tag + 4, pin + 7, n - 7);   // Y Mo D N
        tag[n - 7 + 4] = 0;
    } else {
        uint8_t mac[6] = {0};
        WiFi.macAddress(mac);
        snprintf(tag, sizeof(tag), "%03u-%02X%02X", static_cast<unsigned>(identityGet().product_id), mac[4], mac[5]);
    }
    snprintf(g_apSsid, sizeof(g_apSsid), "Nixie-%s", tag);
    snprintf(g_hostname, sizeof(g_hostname), "nixie-%s", tag);
    for (char* c = g_hostname; *c; ++c) *c = static_cast<char>(tolower(static_cast<unsigned char>(*c)));

    WiFi.persistent(false);       // учётные данные храним сами (config), не в NVS драйвера
    WiFi.setAutoReconnect(true);
    WiFi.setHostname(g_hostname);
    WiFi.onEvent(onWifiEvent, ARDUINO_EVENT_WIFI_STA_DISCONNECTED);
    WiFi.onEvent(onWifiEvent, ARDUINO_EVENT_WIFI_AP_STACONNECTED);
    g_mode = config.wifi_mode <= 2 ? config.wifi_mode : 0;
    WiFi.mode(WIFI_STA);
    WiFi.setSleep(false);

    if (g_mode != 0) {
        // точка доступа при включении — всегда, в любом режиме: гарантированный вход на часы
        startAp();
        applyRadio();
        Console.printf("\n[NET] Работа Wi-Fi: %s", g_mode == 1 ? "только для синхронизации времени" : "выключен");
    } else if (anyConfigured()) {
        // точка доступа при включении — всегда: зайти на часы, даже если сеть есть, но недоступна с телефона
        startAp();
        g_firstSlot = slotConfigured(1) ? 1 : 2;
        beginSlot(g_firstSlot);
    } else {
        g_state = NetState::NoNetworks;
        Console.print("\n[NET] Сети WiFi не заданы — открываю точку доступа для настройки");
        startAp();
    }
}

void netProcess() {
    if (g_apActive) {
        g_dns.processNextRequest();
    }

    const uint32_t now = millis();
    // окно точки доступа истекло — гасим, есть сеть или нет
    if (g_apActive && netApSecondsLeft() == 0) stopAp();
    if (g_modeApplyAt != 0 && static_cast<int32_t>(now - g_modeApplyAt) >= 0) {
        g_modeApplyAt = 0;
        applyMode(config.wifi_mode);
    }
    if (g_mode == 2) {
        applyRadio();   // поиск сетей мог включить клиента — снова выключаем
        return;
    }
    if (g_mode == 1) {
        if (!g_win) {
            if (g_reconnectAt != 0 && static_cast<int32_t>(now - g_reconnectAt) >= 0) {
                g_reconnectAt = 0;
                openTimeWindow(true);   // новую сеть проверяем сразу — заодно синхронизируем время
            }
            applyRadio();
            return;
        }
        if (static_cast<int32_t>(now - g_winUntil) >= 0) {
            closeTimeWindow(g_winSyncStarted ? "синхронизация не уложилась в отведённое время" : "сеть не ответила");
            return;
        }
        switch (g_state) {
            case NetState::Connecting:
                if (WiFi.status() == WL_CONNECTED) {
                    g_state = NetState::Connected;
                    Console.printf("\n[NET] Подключено к %s для синхронизации", slotSsid(g_slot));
                    syncTimeAsync(g_winForce);
                    g_winSyncStarted = true;
                } else if (static_cast<int32_t>(now - g_deadline) >= 0 || reasonIsFinal(g_lastReason)) {
                    Console.printf("\n[NET] НЕ ПОДКЛЮЧИЛОСЬ к %s: %s (код %u)", slotSsid(g_slot),
                                   reasonText(g_lastReason), static_cast<unsigned>(g_lastReason));
                    if (!nextSlot()) closeTimeWindow("сеть не ответила");
                }
                break;
            case NetState::Connected:
                if (g_winSyncStarted && !isSyncInProgress()) closeTimeWindow("синхронизация выполнена");
                else if (WiFi.status() != WL_CONNECTED && !isSyncInProgress()) closeTimeWindow("связь потеряна");
                break;
            default:
                break;
        }
        return;
    }
    if (g_reconnectAt != 0 && static_cast<int32_t>(now - g_reconnectAt) >= 0) {
        g_reconnectAt = 0;
        uint8_t slot = g_reconnectSlot;
        if (!slotConfigured(slot)) slot = slotConfigured(1) ? 1 : 2;
        if (slotConfigured(slot)) {
            g_firstSlot = slot;
            g_reportResult = true;
            beginSlot(slot);
        } else {
            stopSta();
            applyRadio();
        }
        return;
    }
    switch (g_state) {
        case NetState::NoNetworks:
            if (anyConfigured()) {          // сеть задали — пробуем
                g_firstSlot = slotConfigured(1) ? 1 : 2;
                beginSlot(g_firstSlot);
            } else {
                applyRadio();               // сетей нет — клиент Wi-Fi выключен (после поиска сетей тоже)
            }
            break;

        case NetState::Connecting:
            if (WiFi.status() == WL_CONNECTED) {
                g_state = NetState::Connected;
                Console.printf("\n[NET] ПОДКЛЮЧЕНО: %s, IP %s, сигнал %d dBm, http://%s.local/",
                               slotSsid(g_slot), WiFi.localIP().toString().c_str(), WiFi.RSSI(), g_hostname);
                startMdns();
                g_reportResult = false;
                g_failRounds = g_authFailRounds = 0;
                g_roundAuthOnly = true;
                if (g_syncPending) {   // синхронизацию просили до подключения (например, при включении)
                    g_syncPending = false;
                    syncTimeAsync(g_syncPendingForce);
                }
            } else if (static_cast<int32_t>(now - g_deadline) >= 0 || reasonIsFinal(g_lastReason)) {
                Console.printf("\n[NET] НЕ ПОДКЛЮЧИЛОСЬ к %s: %s (код %u)", slotSsid(g_slot),
                               reasonText(g_lastReason), static_cast<unsigned>(g_lastReason));
                diagCount(DIAG_WIFI_FAIL);
                if (!reasonIsAuth(g_lastReason)) g_roundAuthOnly = false;
                if (!nextSlot()) {
                    WiFi.disconnect(false, false);
                    g_reportResult = false;
                    g_authFailRounds = g_roundAuthOnly ? g_authFailRounds + 1 : 0;
                    g_roundAuthOnly = true;
                    if (g_failRounds < 255) ++g_failRounds;
                    if (g_authFailRounds >= kAuthStopRounds) {
                        g_state = NetState::Stopped;
                        Console.print("\n[NET] Пароль не подходит — попытки подключения остановлены до смены сети "
                                      "в настройках или перезапуска часов");
                        break;
                    }
                    const uint8_t i = g_failRounds - 1 < 4 ? g_failRounds - 1 : 4;
                    g_state = NetState::RetryWait;
                    g_deadline = now + kRetryMs[i];
                    Console.printf("\n[NET] Следующая попытка через %lu мин", static_cast<unsigned long>(kRetryMs[i] / 60000));
                    // точку доступа заново не открываем: часы могут работать без сети годами,
                    // открытая точка доступа — лишняя дыра и засорение эфира (окно — только при включении)
                }
            }
            break;

        case NetState::Connected:
            if (WiFi.status() != WL_CONNECTED) {
                Console.print("\n[NET][WARN] Связь с сетью потеряна, переподключаюсь");
                diagCount(DIAG_WIFI_LOST);
                g_firstSlot = g_slot;
                beginSlot(g_slot);
            }
            break;

        case NetState::Stopped:
            break;

        case NetState::RetryWait:
            if (!anyConfigured()) {
                g_state = NetState::NoNetworks;
            } else if (static_cast<int32_t>(now - g_deadline) >= 0 && WiFi.softAPgetStationNum() == 0) {
                // пока к точке доступа кто-то подключён (настраивает), не переключаем радио
                g_firstSlot = slotConfigured(1) ? 1 : 2;
                beginSlot(g_firstSlot);
            }
            break;
    }
}

void netReconnect(uint8_t slot) {
    g_failRounds = g_authFailRounds = 0;   // сеть сменили — пробуем с начала
    g_roundAuthOnly = true;
    // Не рвём связь сразу: команда могла прийти из веба по этой же сети — даём отправить ответ
    g_reconnectSlot = slot;
    g_reconnectAt = millis() + 1500;
    if (g_reconnectAt == 0) g_reconnectAt = 1;
    Console.print("\n[NET] Переподключение к новой сети через 1,5 с...");
}

void netForgetSlot(uint8_t slot) {
    char* ssid = slot == 1 ? config.wifi_ssid : config.wifi_ssid_2;
    char* pass = slot == 1 ? config.wifi_pass : config.wifi_pass_2;
    if (ssid[0] == '\0') {
        Console.printf("\nСеть %u не задана", static_cast<unsigned>(slot));
        return;
    }
    Console.printf("\n[NET] Сеть %u (%s) удалена", static_cast<unsigned>(slot), ssid);
    const bool wasCurrent = g_slot == slot && g_state != NetState::NoNetworks;
    memset(ssid, 0, sizeof(config.wifi_ssid));
    memset(pass, 0, sizeof(config.wifi_pass));
    saveConfig();
    if (g_mode != 0) return;   // в других режимах сети читаются при следующем окне синхронизации
    if (!wasCurrent && g_state == NetState::Connected) return;   // работаем через другую сеть — не трогаем
    // Не рвём связь сразу: команда могла прийти из веба по этой же сети — даём отправить ответ
    g_failRounds = g_authFailRounds = 0;
    g_roundAuthOnly = true;
    g_reconnectSlot = slot == 1 ? 2 : 1;
    g_reconnectAt = millis() + 1500;
    if (g_reconnectAt == 0) g_reconnectAt = 1;
    if (anyConfigured()) Console.printf("\n[NET] Через 1,5 с — подключение к сети %u", static_cast<unsigned>(g_reconnectSlot));
    else Console.print("\n[NET] Сетей не осталось: клиент Wi-Fi выключается, работает только точка доступа");
}

void netRequestTimeSync(bool force) {
    if (g_mode == 2) {
        Console.print("\n[SYNC] Wi-Fi выключен — время идёт от часов реального времени");
        return;
    }
    if (g_mode == 1) {
        openTimeWindow(force);
        return;
    }
    if (netIsConnected() || !anyConfigured()) {
        syncTimeAsync(force);
    } else {
        g_syncPending = true;
        g_syncPendingForce = g_syncPendingForce || force;
        Console.print("\n[SYNC] Синхронизация — как только подключимся к сети");
    }
}

uint8_t netWifiMode() { return g_mode; }
bool netTimeWindowActive() { return g_win; }
bool netStaAccessAllowed() { return g_mode == 0; }

void netSetWifiMode(uint8_t mode) {
    if (mode > 2 || mode == config.wifi_mode) return;
    config.wifi_mode = mode;
    saveConfig();
    // применяем через 1,5 с: команда могла прийти по этой же сети — даём отправить ответ
    g_modeApplyAt = millis() + 1500;
    if (g_modeApplyAt == 0) g_modeApplyAt = 1;
}

void netApOn() {
    startAp();
    g_apLastAct = millis();
}

void netApActivity() {
    if (g_apActive) g_apLastAct = millis();
}

int32_t netApSecondsLeft() {
    if (!g_apActive) return 0;
    if (config.ap_minutes == 0) return -1;
    const uint32_t passed = millis() - g_apLastAct, limit = static_cast<uint32_t>(config.ap_minutes) * 60000UL;
    return passed >= limit ? 0 : static_cast<int32_t>((limit - passed + 999) / 1000);
}

bool netApMinutesValid(long m) {
    return m == 0 || m == 3 || m == 5 || m == 10 || m == 15 || m == 30 || m == 45 || m == 60;
}

bool netIsConnected() { return WiFi.status() == WL_CONNECTED; }
bool netIsApActive() { return g_apActive; }
const char* netHostname() { return g_hostname; }
const char* netApSsid() { return g_apSsid; }
String netIpString() { return netIsConnected() ? WiFi.localIP().toString() : String(); }
String netApIpString() { return g_apActive ? WiFi.softAPIP().toString() : String(); }
int netRssi() { return netIsConnected() ? WiFi.RSSI() : 0; }
String netConnectedSsid() { return netIsConnected() ? WiFi.SSID() : String(); }

void netPrintStatus() {
    static const char* const names[] = {"подключаться к сети", "только для синхронизации времени", "выключен"};
    Console.printf("\n[NET] Работа Wi-Fi: %s%s", names[g_mode], g_win ? " (идёт синхронизация)" : "");
    Console.printf("\n[NET] Сеть: %s", netIsConnected() ? "подключено" : "нет подключения");
    if (netIsConnected()) {
        Console.printf(" — %s, IP %s, %d dBm, http://%s.local/", WiFi.SSID().c_str(),
                       WiFi.localIP().toString().c_str(), WiFi.RSSI(), g_hostname);
    }
    Console.printf("\n[NET] Точка доступа: %s", g_apActive ? g_apSsid : "выкл");
    if (g_apActive) Console.printf(", http://%s/", WiFi.softAPIP().toString().c_str());
    const int32_t left = netApSecondsLeft();
    if (g_apActive && left > 0) Console.printf(", погаснет через %ld мин %ld с", static_cast<long>(left / 60), static_cast<long>(left % 60));
    if (config.ap_minutes) Console.printf("\n[NET] Время работы точки доступа: %u мин после включения и последнего действия", static_cast<unsigned>(config.ap_minutes));
    else Console.print("\n[NET] Время работы точки доступа: без ограничения");
    Console.println();
}
