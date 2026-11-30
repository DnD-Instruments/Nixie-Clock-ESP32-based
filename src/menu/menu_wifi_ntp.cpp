#include "console_io.h"
#include "menu/menu_manager.h"

#include "config.h"
#include "time_utils.h"
#include "ota_manager.h"

#include <Arduino.h>
#include <WiFi.h>

namespace {

static volatile bool wifiScanInProgress = false;

// Результат последнего сканирования — для выбора сети по номеру (w1 <N> / w2 <N>).
constexpr int kMaxScanNetworks = 50;
static String g_scanSsid[kMaxScanNetworks];
static bool g_scanOpen[kMaxScanNetworks];
static volatile int g_scanCount = 0;

static void wifiScanTask(void* param) {
    (void)param;

    Console.println("\n[WiFi] Сканирование доступных WiFi сетей...");
    g_scanCount = 0;
    const int n = WiFi.scanNetworks(false, true);
    int count = 0;
    if (n > 0) {
        // Сети приходят отсортированными по уровню сигнала; одинаковые SSID (несколько точек
        // одной сети) показываем один раз — с лучшим сигналом. Скрытые сети пропускаем.
        for (int i = 0; i < n && count < kMaxScanNetworks; ++i) {
            const String ssid = WiFi.SSID(i);
            if (ssid.length() == 0) continue;
            bool dup = false;
            for (int j = 0; j < count; ++j) {
                if (g_scanSsid[j] == ssid) { dup = true; break; }
            }
            if (dup) continue;
            g_scanSsid[count] = ssid;
            g_scanOpen[count] = (WiFi.encryptionType(i) == WIFI_AUTH_OPEN);
            Console.printf("%d: %s (RSSI: %d dBm)%s\n", count + 1, ssid.c_str(), WiFi.RSSI(i),
                          g_scanOpen[count] ? " Open" : "");
            ++count;
        }
    }

    if (count == 0) {
        Console.println("[WiFi] Нет доступных сетей");
    } else {
        Console.printf("[WiFi] Найдено сетей: %d\n", count);
        Console.println("\nВыбор сети из списка:");
        Console.println("  w1 <номер>  - записать в основную сеть (сеть 1), например: w1 18");
        Console.println("  w2 <номер>  - записать в резервную сеть (сеть 2), например: w2 3");
        Console.println("После выбора часы попросят пароль (для открытой сети - не попросят).");
    }

    g_scanCount = count;
    WiFi.scanDelete();
    wifiScanInProgress = false;
    vTaskDelete(NULL);
}

// Номер из последнего сканирования -> SSID. true — аргумент это номер сети из списка.
static bool resolveScannedNetwork(const String& token, String& ssidOut, bool& openOut) {
    if (wifiScanInProgress || g_scanCount <= 0 || token.length() == 0 || token.length() > 2) {
        return false;
    }
    for (size_t i = 0; i < token.length(); ++i) {
        if (!isDigit(token[i])) return false;
    }
    const int idx = token.toInt();
    if (idx < 1 || idx > g_scanCount) return false;
    ssidOut = g_scanSsid[idx - 1];
    openOut = g_scanOpen[idx - 1];
    return true;
}

// ---------- Проверочное подключение после ввода сети ----------
static volatile bool wifiTestInProgress = false;
static volatile uint8_t g_lastDisconnectReason = 0;
static uint8_t g_testSlot = 1;

static void onWifiTestEvent(WiFiEvent_t event, WiFiEventInfo_t info) {
    if (event == ARDUINO_EVENT_WIFI_STA_DISCONNECTED) {
        g_lastDisconnectReason = info.wifi_sta_disconnected.reason;
    }
}

static const char* wifiFailReasonText(uint8_t reason, wl_status_t st) {
    switch (reason) {
        case WIFI_REASON_NO_AP_FOUND: return "сеть не найдена (вне зоны или неверный SSID)";
        case WIFI_REASON_AUTH_FAIL:
        case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
        case WIFI_REASON_HANDSHAKE_TIMEOUT:
        case WIFI_REASON_802_1X_AUTH_FAILED: return "неверный пароль";
        case WIFI_REASON_ASSOC_FAIL:
        case WIFI_REASON_AUTH_EXPIRE: return "точка доступа не приняла подключение";
        default: break;
    }
    if (st == WL_NO_SSID_AVAIL) return "сеть не найдена (вне зоны или неверный SSID)";
    if (st == WL_CONNECT_FAILED) return "ошибка подключения (вероятно, неверный пароль)";
    return "нет ответа за отведённое время";
}

static void wifiTestTask(void* param) {
    (void)param;
    const char* ssid = (g_testSlot == 1) ? config.wifi_ssid : config.wifi_ssid_2;
    const char* pass = (g_testSlot == 1) ? config.wifi_pass : config.wifi_pass_2;

    Console.printf("\n[WiFi] Проверка подключения к '%s'...\n", ssid);
    g_lastDisconnectReason = 0;
    const wifi_event_id_t evId = WiFi.onEvent(onWifiTestEvent, ARDUINO_EVENT_WIFI_STA_DISCONNECTED);

    WiFi.mode(WIFI_STA);
    WiFi.disconnect(false, false);
    delay(50);
    WiFi.begin(ssid, pass);

    const uint32_t deadline = millis() + 15000UL;
    wl_status_t st = WiFi.status();
    while (millis() < deadline) {
        st = WiFi.status();
        if (st == WL_CONNECTED) break;
        // Неверный пароль / нет сети — драйвер сообщает причину, дальше ждать незачем
        if (g_lastDisconnectReason == WIFI_REASON_AUTH_FAIL ||
            g_lastDisconnectReason == WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT ||
            g_lastDisconnectReason == WIFI_REASON_HANDSHAKE_TIMEOUT ||
            g_lastDisconnectReason == WIFI_REASON_NO_AP_FOUND) {
            break;
        }
        delay(200);
    }

    if (st == WL_CONNECTED) {
        Console.printf("[WiFi] ПОДКЛЮЧЕНО: '%s', IP %s, сигнал %d dBm\n",
                      ssid, WiFi.localIP().toString().c_str(), WiFi.RSSI());
    } else {
        Console.printf("[WiFi] НЕ ПОДКЛЮЧИЛОСЬ к '%s': %s (код %u). Данные сохранены — проверьте и введите снова\n",
                      ssid, wifiFailReasonText(g_lastDisconnectReason, st),
                      static_cast<unsigned>(g_lastDisconnectReason));
    }

    // Проверка не держит WiFi: им пользуются синхронизация и OTA, когда им нужно
    WiFi.removeEvent(evId);
    WiFi.disconnect(false, false);
    wifiTestInProgress = false;
    Console.print("> ");
    vTaskDelete(NULL);
}

static void startWifiTest(uint8_t slot) {
    if (wifiTestInProgress || wifiScanInProgress) {
        Console.println("[WiFi] Проверка подключения отложена: идёт сканирование или другая проверка");
        return;
    }
    if (otaIsEnabled() || isSyncInProgress()) {
        Console.println("[WiFi] Проверка подключения пропущена: WiFi сейчас занят (OTA или синхронизация)");
        return;
    }
    g_testSlot = slot;
    wifiTestInProgress = true;
    if (xTaskCreatePinnedToCore(wifiTestTask, "wifi_test", 6144, NULL, 1, NULL, 0) != pdPASS) {
        wifiTestInProgress = false;
        Console.println("[WiFi] Ошибка запуска проверки подключения");
    }
}

// Запись сети в слот 1 (основная) или 2 (резервная) + проверочное подключение.
static void storeWifiCredentials(uint8_t slot, const String& ssid, const String& password) {
    char* ssidDst = (slot == 1) ? config.wifi_ssid : config.wifi_ssid_2;
    char* passDst = (slot == 1) ? config.wifi_pass : config.wifi_pass_2;
    const size_t ssidSize = sizeof(config.wifi_ssid);
    const size_t passSize = sizeof(config.wifi_pass);
    if (ssid.length() == 0 || ssid.length() >= ssidSize || password.length() >= passSize) {
        Console.printf("Недопустимая длина SSID или пароля (SSID 1..%u, пароль до %u символов)\n",
                      static_cast<unsigned>(ssidSize - 1), static_cast<unsigned>(passSize - 1));
        return;
    }
    strlcpy(ssidDst, ssid.c_str(), ssidSize);
    strlcpy(passDst, password.c_str(), passSize);
    Console.printf("Данные для подключения к WiFi (%s) установлены: SSID='%s'\n",
                  slot == 1 ? "сеть 1" : "сеть 2, резервная", ssidDst);
    saveConfig();
    Console.println("WiFi настройки сохранены во flash");
    startWifiTest(slot);
}

// wifi / wifi2 <SSID> <пароль> — ручной ввод
static void setWifiCredentialsManual(uint8_t slot, String args) {
    args.trim();
    const int spaceIdx = args.indexOf(' ');
    if (spaceIdx == -1) {
        Console.println("Нужно указать SSID и пароль. Выбор из списка: wifi scan, затем w1 <номер> / w2 <номер>");
        return;
    }
    String ssid = args.substring(0, spaceIdx);
    String password = args.substring(spaceIdx + 1);
    ssid.trim();
    password.trim();
    storeWifiCredentials(slot, ssid, password);
}

// Выбор сети из сканирования: w1 <номер> / w2 <номер>. Пароль — следующей строкой.
static uint8_t g_pendingSlot = 0;   // 0 — пароль не ожидается
static String g_pendingSsid;

static void selectScannedNetwork(uint8_t slot, String token) {
    token.trim();
    String ssid;
    bool open = false;
    if (g_scanCount <= 0) {
        Console.println("Список сетей пуст: сначала выполните 'wifi scan'");
        return;
    }
    if (!resolveScannedNetwork(token, ssid, open)) {
        Console.printf("Нет сети с номером '%s' в списке (1..%d). Пример: w%u 3\n",
                      token.c_str(), static_cast<int>(g_scanCount), static_cast<unsigned>(slot));
        return;
    }
    if (open) {
        Console.printf("Сеть '%s' открытая, пароль не нужен\n", ssid.c_str());
        storeWifiCredentials(slot, ssid, String(""));
        return;
    }
    g_pendingSlot = slot;
    g_pendingSsid = ssid;
    Console.printf("Сеть '%s' -> %s.\nВведите пароль (пустая строка или 'cancel' - отмена):\n> ",
                  ssid.c_str(), slot == 1 ? "сеть 1 (основная)" : "сеть 2 (резервная)");
}

// true — строка была паролем для выбранной сети (или отменой)
static bool handlePendingPassword(const String& line) {
    if (g_pendingSlot == 0) return false;
    const uint8_t slot = g_pendingSlot;
    const String ssid = g_pendingSsid;
    g_pendingSlot = 0;
    g_pendingSsid = "";
    if (line.length() == 0 || line.equalsIgnoreCase("cancel")) {
        Console.println("Выбор сети отменён");
        return true;
    }
    storeWifiCredentials(slot, ssid, line);
    return true;
}

} // namespace

// ======================= МЕНЮ WIFI/NTP (уровень 2) =======================

void printWifiMenu() {
    Console.println("\n=== WI-FI И NTP ===");

    Console.println("\nТекущие параметры:");
    Console.printf("  WiFi SSID (сеть 1): %s\n", strlen(config.wifi_ssid) > 0 ? config.wifi_ssid : "(не установлено)");
    Console.printf("  WiFi SSID (сеть 2, резервная): %s\n", strlen(config.wifi_ssid_2) > 0 ? config.wifi_ssid_2 : "(не установлено)");
    Console.printf("  NTP сервер 1: %s\n", config.ntp_server_1);
    Console.printf("  NTP сервер 2: %s\n", config.ntp_server_2);
    Console.printf("  NTP сервер 3: %s\n", config.ntp_server_3);
    if (config.time_config.last_ntp_sync) {
        time_t t = (time_t)config.time_config.last_ntp_sync;
        struct tm tm;
        localtime_r(&t, &tm);
        Console.printf("  Время последней синхронизации: %02d:%02d\n", tm.tm_hour, tm.tm_min);
    } else {
        Console.println("  Время последней синхронизации: (нет данных)");
    }

    Console.println("\nКоманды:");
    Console.println("  wifi scan     - Сканировать доступные сети");
    Console.println("  w1 <номер>    - Основная сеть (сеть 1) из списка 'wifi scan', пароль следом");
    Console.println("  w2 <номер>    - Резервная сеть (сеть 2) из списка 'wifi scan', пароль следом");
    Console.println("  wifi [SSID] [PASSWORD] - Данные основной сети WIFI вручную (сеть 1)");
    Console.println("  wifi2 [SSID] [PASSWORD] - Данные резервной сети WIFI вручную (сеть 2)");
    Console.println("  set ntp1 <SERVER> - Задать NTP сервер 1");
    Console.println("  set ntp2 <SERVER> - Задать NTP сервер 2");
    Console.println("  set ntp3 <SERVER> - Задать NTP сервер 3");

    printMappingMenuCommands();  // Управление меню
}

void handleWifiMenu(String command) {
    // Ожидается пароль к сети, выбранной w1/w2: строка целиком — пароль (до общих команд меню)
    if (handlePendingPassword(command)) return;
    if (handleCommonMenuCommands(command, printWifiMenu)) return;

    String lower = command;
    lower.toLowerCase();
    if (lower.startsWith("w1 ") || lower.startsWith("w2 ")) {
        selectScannedNetwork(lower[1] == '1' ? 1 : 2, command.substring(3));
        return;
    }
    else if (command.equals("wifi scan")) {
        if (wifiScanInProgress) {
            Console.println("[WiFi] Сканирование уже выполняется...");
        } else {
            wifiScanInProgress = true;
            BaseType_t result = xTaskCreatePinnedToCore(
                wifiScanTask,
                "wifi_scan",
                8192,
                NULL,
                1,
                NULL,
                0
            );

            if (result != pdPASS) {
                wifiScanInProgress = false;
                Console.println("[WiFi] Ошибка запуска сканирования");
            } else {
                Console.println("[WiFi] Сканирование запущено в фоне");
            }
        }
    }
    else if (command.startsWith("wifi ")) {
        setWifiCredentialsManual(1, command.substring(5));
    }
    else if (command.startsWith("wifi2 ")) {
        setWifiCredentialsManual(2, command.substring(6));
    }
    else if (command.startsWith("set ntp1 ") || command.startsWith("set ntp2 ") || command.startsWith("set ntp3 ") || command.startsWith("set ntp ")) {
        uint8_t index = 1;
        String server;

        if (command.startsWith("set ntp1 ")) {
            index = 1;
            server = command.substring(9);
        } else if (command.startsWith("set ntp2 ")) {
            index = 2;
            server = command.substring(9);
        } else if (command.startsWith("set ntp3 ")) {
            index = 3;
            server = command.substring(9);
        } else {
            index = 1;
            server = command.substring(8);
        }

        server.trim();
        updateNTPServer(index, server.c_str());

        // Если WiFi ещё не настроен, уведомляем и не пытаемся синхронизировать
        if (strlen(config.wifi_ssid) == 0) {
            Console.println("\nWiFi не настроен, синхронизация NTP невозможна (установите WiFi)");
        } else {
            Console.print("\nПытаюсь синхронизироваться с новым NTP сервером...");
            syncTimeAsync(true, index);
            Console.println("\nСинхронизация NTP запущена, результат будет в логе\n");
        }
    }
    else {
        Console.println("Неизвестная команда. Введите 'help' для справки");
    }
}
