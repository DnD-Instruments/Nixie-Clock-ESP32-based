#include "ota_manager.h"

#include "config.h"
#include "time_utils.h"
#include "ble_terminal.h"
#include "fw_descriptor.h"
#include "identity.h"
#include "platform_profile.h"
#include "profiles.h"

#include <WiFi.h>
#include <ArduinoOTA.h>
#include <esp_ota_ops.h>

namespace {
volatile bool g_otaBusy = false;
bool g_otaEnabled = false;
bool g_wifiOwnedByOta = false;
unsigned long g_windowDeadlineMs = 0;
bool g_bleWasEnabledBeforeOta = false;
bool g_otaDisableInProgress = false;
unsigned long g_lastProgressMs = 0;
unsigned int g_lastProgressPercent = 0;
size_t g_otaImageSize = 0;
void (*g_otaTransferStartCallback)() = nullptr;

bool connectWifiForOta() {
    if (WiFi.status() == WL_CONNECTED) {
        g_wifiOwnedByOta = false;
        return true;
    }

    WiFi.mode(WIFI_STA);
    WiFi.setSleep(false);
    WiFi.disconnect(true);
    delay(50);

    struct Cred {
        const char* ssid;
        const char* pass;
        const char* label;
    };

    Cred creds[2] = {
        {config.wifi_ssid, config.wifi_pass, "1"},
        {config.wifi_ssid_2, config.wifi_pass_2, "2"}
    };

    const uint32_t overallDeadline = millis() + OTA_CONNECT_TIMEOUT_MS;

    for (const auto& c : creds) {
        if (!c.ssid || c.ssid[0] == '\0') {
            continue;
        }

        const uint32_t attemptDeadline = millis() + OTA_CONNECT_TIMEOUT_MS / 2UL;
        Serial.printf("\n[OTA] -> [WiFi] Подключение к сети %s: %s", c.label, c.ssid);
        WiFi.begin(c.ssid, c.pass);

        while (WiFi.status() != WL_CONNECTED && millis() < attemptDeadline) {
            delay(200);
            Serial.print(".");
            yield();
        }

        if (WiFi.status() == WL_CONNECTED) {
            g_wifiOwnedByOta = true;
            Serial.printf("\n[OTA] -> [WiFi] Подключено к: %s", c.ssid);
            return true;
        }

        Serial.printf("\n[OTA] -> [WiFi] Сеть %s недоступна, пробуем следующую", c.ssid);
        WiFi.disconnect(true);
        delay(100);

        if (millis() >= overallDeadline) {
            break;
        }
    }

    g_wifiOwnedByOta = false;
    Serial.print("\n[OTA] -> [WiFi] Нет доступной WiFi для OTA. Прерываем запуск.");
    return false;
}

// Проверка принятого образа до перезагрузки (MEMORY_PROTECTION §4):
// изделие и плата — по профилям из дескриптора образа, anti-downgrade — по версии.
bool verifyReceivedImage(const esp_partition_t* part, size_t imageSize) {
    FwDescriptor d;
    if (!fwDescriptorFindInPartition(part, imageSize, d)) {
        Serial.print("\n[OTA][REJECT] В образе нет дескриптора — это не прошивка часов");
        return false;
    }
    d.version_str[sizeof(d.version_str) - 1] = '\0';
    Serial.printf("\n[OTA] Новый образ: %s (изделие образа %03u)", d.version_str,
                  static_cast<unsigned>(d.image_product_id));

    const DeviceIdentity& id = identityGet();
    bool profileOk = false;
    for (uint8_t i = 0; i < d.profile_count; ++i) {
        if (d.profiles[i].product_id == id.product_id &&
            fwHwRevisionMatches(id.hw_revision, d.profiles[i].hw_revision)) {
            profileOk = true;
            break;
        }
    }
    if (!profileOk) {
        char hw[16];
        identityFormatHw(id.hw_revision, hw, sizeof(hw));
        Serial.printf("\n[OTA][REJECT] Образ не поддерживает это устройство (изделие %03u, плата %s)",
                      static_cast<unsigned>(id.product_id), hw);
        return false;
    }

    const FwDescriptor& self = fwDescriptorSelf();
    if (d.fw_version < self.fw_version) {
        Serial.printf("\n[OTA][REJECT] Понижение версии запрещено: 0x%06lX < 0x%06lX",
                      static_cast<unsigned long>(d.fw_version), static_cast<unsigned long>(self.fw_version));
        return false;
    }
    return true;
}

void setupCallbacks() {
    ArduinoOTA.onStart([]() {
        g_otaBusy = true;
        g_otaImageSize = 0;
        g_lastProgressMs = millis();
        g_lastProgressPercent = 0;
        const char* type = (ArduinoOTA.getCommand() == U_FLASH) ? "прошивка" : "файловая система";
        Serial.printf("\n[OTA] START: %s", type);
        if (g_otaTransferStartCallback) {
            g_otaTransferStartCallback();
        }
    });

    ArduinoOTA.onEnd([]() {
        g_otaBusy = false;
        Serial.print("\n[OTA] END: приём завершён, проверяю образ");

        if (ArduinoOTA.getCommand() != U_FLASH) {
            // Файловая система — не прошивка, проверка профилей к ней не относится
            Serial.print("\n[OTA] Файловая система записана, перезагрузка");
            delay(200);
            ESP.restart();
            return;
        }

        const esp_partition_t* fresh = esp_ota_get_boot_partition();
        const esp_partition_t* running = esp_ota_get_running_partition();
        if (fresh != nullptr && fresh != running && verifyReceivedImage(fresh, g_otaImageSize)) {
            Serial.print("\n[OTA] Образ принят, перезагрузка. Новая прошивка подтвердит себя после старта");
            delay(200);
            ESP.restart();
            return;
        }

        // Отказ: возвращаем загрузку на текущий раздел, устройство продолжает работать
        if (running != nullptr) {
            esp_ota_set_boot_partition(running);
        }
        Serial.print("\n[OTA] Обновление отклонено, остаётся текущая прошивка");
    });

    ArduinoOTA.onProgress([](unsigned int progress, unsigned int total) {
        unsigned int percent = (total > 0) ? (progress * 100U / total) : 0;
        g_otaImageSize = total;
        g_lastProgressMs = millis();
        if (percent >= g_lastProgressPercent + 5 || percent == 100) {
            g_lastProgressPercent = percent;
            Serial.printf("\n[OTA] Progress: %u%%", percent);
        }
    });

    ArduinoOTA.onError([](ota_error_t error) {
        g_otaBusy = false;
        Serial.printf("\n[OTA] ERROR[%u]", static_cast<unsigned>(error));
        if (error == OTA_AUTH_ERROR) Serial.print(" auth");
        if (error == OTA_BEGIN_ERROR) Serial.print(" begin");
        if (error == OTA_CONNECT_ERROR) Serial.print(" connect");
        if (error == OTA_RECEIVE_ERROR) Serial.print(" receive");
        if (error == OTA_END_ERROR) Serial.print(" end");
    });
}
}

void otaSetTransferStartCallback(void (*callback)()) {
    g_otaTransferStartCallback = callback;
}

void otaInit() {
    // Инициализация выполняется при otaEnable(), т.к. нужен активный WiFi.
}

bool otaEnable(uint32_t windowMs) {
    if (isSyncInProgress()) {
        Serial.print("\n[OTA] Сначала дождитесь окончания sync");
        return false;
    }

#ifndef OTA_PASSWORD
    Serial.print("\n[OTA] В этой сборке OTA выключена: нет ota_password в secrets.ini");
    return false;
#else
    // OTA — подфункция: любая неудача здесь только сообщается и ничего не блокирует.
    const bool haveNetworks = (config.wifi_ssid[0] != '\0') || (config.wifi_ssid_2[0] != '\0');
    if (!haveNetworks) {
        Serial.print("\n[OTA] Сети WiFi не заданы (меню -> WiFi), OTA недоступна");
        return false;
    }

    // Сначала WiFi, и только при успехе выключаем BLE. Раньше BLE выключался заранее и при
    // неудаче включался снова — повторная инициализация BLE после deinit(true) вешала устройство.
    if (!connectWifiForOta()) {
        WiFi.disconnect(false, false);
        g_wifiOwnedByOta = false;
        Serial.print("\n[OTA] WiFi недоступен, OTA не запущена");
        return false;
    }

    g_bleWasEnabledBeforeOta = bleTerminalIsEnabled();
    if (g_bleWasEnabledBeforeOta) {
        Serial.print("\n[OTA] Временно выключаю BLE для стабильного OTA");
        bleTerminalDisable();
        delay(120);
    }

    constexpr const char* kOtaHostname = "Clockio-OTA";
    constexpr uint16_t kOtaPort = 3232;
    ArduinoOTA.setHostname(kOtaHostname);
    ArduinoOTA.setPort(kOtaPort);
    ArduinoOTA.setPassword(OTA_PASSWORD);
    ArduinoOTA.setRebootOnSuccess(false);  // перезагружаемся сами — только после проверки образа
    setupCallbacks();
    ArduinoOTA.begin();

    g_otaEnabled = true;
    g_windowDeadlineMs = millis() + windowMs;
    g_lastProgressMs = millis();
    g_lastProgressPercent = 0;

    Serial.printf("\n[OTA] READY: %s IP: %s", kOtaHostname, WiFi.localIP().toString().c_str());
    Serial.printf("\n[OTA] Port: %u", static_cast<unsigned>(kOtaPort));
    Serial.printf("\n[OTA] Окно обновления: %lu сек", static_cast<unsigned long>(windowMs / 1000UL));
    return true;
#endif
}

// Подтверждение после OTA (MEMORY_PROTECTION §8): новая прошивка, запущенная впервые,
// считается рабочей, только если опознала изделие. Иначе — откат на предыдущий раздел.
void otaConfirmRunningImage() {
    const esp_partition_t* running = esp_ota_get_running_partition();
    esp_ota_img_states_t state;
    if (running == nullptr || esp_ota_get_state_partition(running, &state) != ESP_OK ||
        state != ESP_OTA_IMG_PENDING_VERIFY) {
        return;
    }
    if (platformIsSafeMode()) {
        Serial.print("\n[OTA][ROLLBACK] Новая прошивка не опознала изделие — откат на предыдущую");
        delay(200);
        esp_ota_mark_app_invalid_rollback_and_reboot();
        return;
    }
    esp_ota_mark_app_valid_cancel_rollback();
    Serial.print("\n[OTA] Новая прошивка подтверждена");
}

void otaDisable() {
    if (!g_otaEnabled) {
        return;
    }

    if (g_otaDisableInProgress) {
        return;
    }
    g_otaDisableInProgress = true;

    // Во время активной передачи не форсируем stop, чтобы не повиснуть в сетевом стеке.
    if (g_otaBusy) {
        Serial.print("\n[OTA] Нельзя выключить во время передачи");
        g_otaDisableInProgress = false;
        return;
    }

    g_otaEnabled = false;
    g_otaBusy = false;
    g_windowDeadlineMs = 0;

    if (g_wifiOwnedByOta) {
        // Безопасный shutdown WiFi без принудительного WIFI_OFF (избегаем зависаний на некоторых S3)
        WiFi.disconnect(false, false);

        const unsigned long t0 = millis();
        while (WiFi.status() == WL_CONNECTED && (millis() - t0) < 1200UL) {
            delay(20);
        }

        if (WiFi.status() == WL_CONNECTED) {
            Serial.print("\n[OTA] WiFi оставлен подключенным (safe-off)");
        } else {
            Serial.print("\n[OTA] WiFi отключен");
        }

        g_wifiOwnedByOta = false;
    }

    if (g_bleWasEnabledBeforeOta) {
        // На некоторых ESP32-S3 повторная BLE init/deinit после OTA вызывает зависания.
        // Оставляем BLE выключенным и предлагаем включить вручную командой bon.
        Serial.print("\n[OTA] BLE оставлен выключенным (включите вручную: bon)");
        g_bleWasEnabledBeforeOta = false;
    }

    Serial.print("\n[OTA] OFF");
    g_otaDisableInProgress = false;
}

void otaProcess() {
    if (!g_otaEnabled) {
        return;
    }

    if (WiFi.status() != WL_CONNECTED) {
        Serial.print("\n[OTA] WiFi потерян, OTA выключен");
        otaDisable();
        return;
    }

    ArduinoOTA.handle();

    const unsigned long now = millis();
    if (g_otaBusy && (now - g_lastProgressMs) >= 5000UL) {
        Serial.printf("\n[OTA] WARN: нет прогресса %lu c (последний %u%%)",
                      static_cast<unsigned long>((now - g_lastProgressMs) / 1000UL),
                      g_lastProgressPercent);
        g_lastProgressMs = now;
    }

    if (!g_otaBusy && g_windowDeadlineMs > 0 && millis() >= g_windowDeadlineMs) {
        Serial.print("\n[OTA] Окно обслуживания закрыто");
        otaDisable();
    }
}

bool otaIsEnabled() {
    return g_otaEnabled;
}

bool otaIsBusy() {
    return g_otaBusy;
}

uint32_t otaSecondsLeft() {
    if (!g_otaEnabled || g_windowDeadlineMs == 0) {
        return 0;
    }

    unsigned long now = millis();
    if (now >= g_windowDeadlineMs) {
        return 0;
    }

    return static_cast<uint32_t>((g_windowDeadlineMs - now) / 1000UL);
}
