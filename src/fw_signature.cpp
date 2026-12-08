#include "fw_signature.h"

#include <Arduino.h>
#include <esp_image_format.h>
#include <esp_ota_ops.h>
#include <esp_partition.h>
#include <mbedtls/ecdsa.h>
#include <mbedtls/sha256.h>

#include "console_io.h"
#include "fw_pubkeys.h"

namespace {

constexpr uint32_t kTrailerLen = 80;   // формат — scripts/sign_image.py
volatile FwSigState g_state = FWSIG_CHECKING;
volatile uint8_t g_keyId = 0;

bool verifyWithKey(const FwPubKey& key, const uint8_t hash[32], const uint8_t* r, const uint8_t* s) {
    mbedtls_ecp_group grp;
    mbedtls_ecp_point q;
    mbedtls_mpi mr, ms;
    mbedtls_ecp_group_init(&grp);
    mbedtls_ecp_point_init(&q);
    mbedtls_mpi_init(&mr);
    mbedtls_mpi_init(&ms);
    bool ok = mbedtls_ecp_group_load(&grp, MBEDTLS_ECP_DP_SECP256R1) == 0 &&
              mbedtls_mpi_read_binary(&q.X, key.x, 32) == 0 &&
              mbedtls_mpi_read_binary(&q.Y, key.y, 32) == 0 &&
              mbedtls_mpi_lset(&q.Z, 1) == 0 &&
              mbedtls_ecp_check_pubkey(&grp, &q) == 0 &&
              mbedtls_mpi_read_binary(&mr, r, 32) == 0 &&
              mbedtls_mpi_read_binary(&ms, s, 32) == 0 &&
              mbedtls_ecdsa_verify(&grp, hash, 32, &q, &mr, &ms) == 0;
    mbedtls_mpi_free(&ms);
    mbedtls_mpi_free(&mr);
    mbedtls_ecp_point_free(&q);
    mbedtls_ecp_group_free(&grp);
    return ok;
}

FwSigState check(uint8_t& keyId) {
    const esp_partition_t* part = esp_ota_get_running_partition();
    if (!part) return FWSIG_ERROR;
    const esp_partition_pos_t pos = {part->address, part->size};
    esp_image_metadata_t meta = {};
    if (esp_image_get_metadata(&pos, &meta) != ESP_OK) return FWSIG_ERROR;
    const uint32_t len = meta.image_len;
    if (len == 0 || len + kTrailerLen > part->size) return FWSIG_NONE;

    uint8_t tr[kTrailerLen];
    if (esp_partition_read(part, len, tr, sizeof(tr)) != ESP_OK) return FWSIG_ERROR;
    uint32_t trLen = 0;
    memcpy(&trLen, tr + 72, 4);
    if (memcmp(tr, "NXSG", 4) != 0 || memcmp(tr + 76, "GSXN", 4) != 0 || tr[4] != 1 || trLen != len) {
        return FWSIG_NONE;
    }
    keyId = tr[5];
    const FwPubKey* key = nullptr;
    for (const FwPubKey& k : kFwPubKeys) {
        if (k.id == keyId) key = &k;
    }
    if (!key) return FWSIG_BAD;

    // SHA-256 образа: читаем раздел кусками, уступая процессор (задача низкого приоритета)
    static uint8_t buf[4096];
    uint8_t hash[32];
    mbedtls_sha256_context ctx;
    mbedtls_sha256_init(&ctx);
    bool ok = mbedtls_sha256_starts_ret(&ctx, 0) == 0;
    for (uint32_t off = 0; ok && off < len; off += sizeof(buf)) {
        const uint32_t n = (len - off) < sizeof(buf) ? (len - off) : sizeof(buf);
        ok = esp_partition_read(part, off, buf, n) == ESP_OK && mbedtls_sha256_update_ret(&ctx, buf, n) == 0;
        vTaskDelay(1);
    }
    ok = ok && mbedtls_sha256_finish_ret(&ctx, hash) == 0;
    mbedtls_sha256_free(&ctx);
    if (!ok) return FWSIG_ERROR;
    return verifyWithKey(*key, hash, tr + 8, tr + 40) ? FWSIG_OK : FWSIG_BAD;
}

void task(void*) {
    vTaskDelay(pdMS_TO_TICKS(15000));   // после старта: сеть, звук и лампы важнее
    uint8_t kid = 0;
    const uint32_t t0 = millis();
    const FwSigState st = check(kid);
    g_keyId = kid;
    g_state = st;
    const unsigned long ms = millis() - t0;
    switch (st) {
        case FWSIG_OK:
            Console.printf("\n[SIG] Подпись прошивки верна (ключ %u, проверка %lu мс)", kid, ms);
            break;
        case FWSIG_NONE:
            Console.print("\n[SIG][WARN] Прошивка без подписи — неофициальная сборка (схема open: работает)");
            break;
        case FWSIG_BAD:
            Console.printf("\n[SIG][ERR] Подпись прошивки НЕВЕРНА (ключ %u) — образ изменён или подписан чужим ключом", kid);
            break;
        default:
            Console.print("\n[SIG][ERR] Не удалось проверить подпись прошивки: образ не читается");
            break;
    }
    vTaskDelete(nullptr);
}

}  // namespace

void fwSignatureStart() {
    if (xTaskCreatePinnedToCore(task, "fw_sig", 6144, nullptr, 1, nullptr, 0) != pdPASS) {
        g_state = FWSIG_ERROR;
        Console.print("\n[SIG][ERR] Не удалось запустить проверку подписи (нет памяти)");
    }
}

FwSigState fwSignatureState() { return g_state; }
uint8_t fwSignatureKeyId() { return g_keyId; }

const char* fwSignatureText() {
    switch (g_state) {
        case FWSIG_CHECKING: return "проверяется";
        case FWSIG_OK: return "верна";
        case FWSIG_NONE: return "нет (неофициальная сборка)";
        case FWSIG_BAD: return "НЕВЕРНА";
        default: return "не проверена (ошибка чтения)";
    }
}
