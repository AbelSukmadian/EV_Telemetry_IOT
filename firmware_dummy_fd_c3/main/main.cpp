// ============================================================================
//  BOARD 2 (ESP32-C3 Mini): Dedicated Dummy Fardriver Simulator ("CONTROLDM164")
//  Service       : 0xFFE0 | Characteristic: 0xFFEC (Notify)
//  Protokol      : Stream 4 paket 16 byte ber-CRC16 (0xE2, 0xE8, 0xD6, 0xF4) @ 5 Hz
//  Auto-detect   : Otomatis ditemukan oleh ESP32-S3 Telemetry (FD_CTRL_MAC = "")
//
//  Dipasangkan dengan Board 1 (ESP32-S3) sebagai Dummy JK BMS agar
//  ESP32-S3 Telemetry terhubung ke KEDUANYA secara simultan & nonstop 100%!
// ============================================================================
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_log.h"
#include "esp_timer.h"
#include "nvs_flash.h"

#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

static const char *TAG = "DUMMY_FD_C3";

static uint16_t          s_val_fd       = 0;
static uint8_t           s_own_addr_type = BLE_OWN_ADDR_PUBLIC;
static volatile uint16_t s_conn         = BLE_HS_CONN_HANDLE_NONE;
static volatile bool     s_sub_fd       = false;
static volatile bool     s_synced       = false;

static inline uint32_t now_ms() { return (uint32_t)(esp_timer_get_time() / 1000); }

// ============================================================================
//  Model Simulasi Fardriver (sinkron 60 dtk/siklus dengan Board 1 JK BMS)
// ============================================================================
struct FdSim {
    const char *phase;
    float volt;
    float cur;
    int   rpm;
    float speed;
    int   gear;
    bool  rev;
    bool  park;
    int   ctrl_temp;
    int   mot_temp;
    int   soc;
};

static FdSim s_sim = {};

static inline void put_le16(uint8_t *d, int o, uint16_t v)
{
    d[o]     = (uint8_t)(v & 0xFF);
    d[o + 1] = (uint8_t)((v >> 8) & 0xFF);
}

static void sim_update(float t_sec)
{
    float c = fmodf(t_sec, 60.0f);
    float soc_wave = 82.0f + 10.0f * sinf(t_sec * 0.015f);

    float target_rpm = 0.0f;
    float target_cur = 0.0f;
    int   gear       = 1;
    bool  rev        = false;
    bool  park       = false;
    const char *phase = "IDLE";

    if (c < 6.0f) {
        phase      = "PARKIR";
        park       = true;
        gear       = 1;
        target_rpm = 0.0f;
        target_cur = 0.0f;
    } else if (c < 26.0f) {
        phase      = "AKSELERASI";
        float u    = (c - 6.0f) / 20.0f;
        target_rpm = 920.0f * u;
        target_cur = 12.0f + 68.0f * sinf(u * 2.4f) + 3.0f * sinf(t_sec * 3.0f);
        if (target_cur < 5.0f) target_cur = 5.0f;
        gear = (u < 0.30f) ? 1 : (u < 0.65f ? 2 : 3);
    } else if (c < 42.0f) {
        phase      = "CRUISE";
        float u    = (c - 26.0f) / 16.0f;
        target_rpm = 650.0f + 45.0f * sinf(u * 6.283f);
        target_cur = 22.0f + 5.0f * sinf(u * 6.283f);
        gear       = 2;
    } else if (c < 52.0f) {
        phase      = "REGEN / REM";
        float u    = (c - 42.0f) / 10.0f;
        target_rpm = 650.0f * (1.0f - u);
        target_cur = -16.0f * sinf(u * 3.14159f);
        gear       = 2;
    } else if (c < 58.0f) {
        phase      = "MUNDUR (R)";
        rev        = true;
        gear       = 1;
        target_rpm = 95.0f;
        target_cur = 6.5f;
    } else {
        phase      = "BERHENTI";
        park       = true;
        gear       = 1;
        target_rpm = 0.0f;
        target_cur = 0.0f;
    }

    float ocv_cell = 3.55f + (soc_wave / 100.0f) * 0.60f;
    float pack_v   = ocv_cell * 20.0f - target_cur * 0.045f;
    if (pack_v < 62.0f) pack_v = 62.0f;
    if (pack_v > 84.0f) pack_v = 84.0f;

    float load_factor = fabsf(target_cur) / 80.0f;
    static float ctrl_t = 34.0f, mot_t = 38.0f;
    ctrl_t += ((32.0f + 22.0f * load_factor) - ctrl_t) * 0.02f;
    mot_t  += ((35.0f + 34.0f * load_factor) - mot_t)  * 0.02f;

    s_sim.phase     = phase;
    s_sim.volt      = pack_v - 0.3f;
    s_sim.cur       = target_cur;
    s_sim.rpm       = (int)lroundf(target_rpm);
    s_sim.speed     = s_sim.rpm * 1.416f * 60.0f / 1000.0f;
    s_sim.gear      = gear;
    s_sim.rev       = rev;
    s_sim.park      = park;
    s_sim.ctrl_temp = (int)lroundf(ctrl_t);
    s_sim.mot_temp  = (int)lroundf(mot_t);
    s_sim.soc       = (int)lroundf(soc_wave);
}

// ============================================================================
//  Pembuat Paket Protokol Fardriver (16 byte + CRC16 init=0x7F3C, poly=0xA001)
// ============================================================================
static uint16_t fd_calc_crc(const uint8_t d[14])
{
    uint16_t crc = 0x7F3C;
    for (int i = 0; i < 14; i++) {
        crc ^= d[i];
        for (int j = 0; j < 8; j++) {
            crc = (crc & 1) ? (uint16_t)((crc >> 1) ^ 0xA001) : (uint16_t)(crc >> 1);
        }
    }
    return crc;
}

static void fd_send_packet(uint16_t conn, uint8_t id, const uint8_t payload[12])
{
    uint8_t pkt[16];
    pkt[0] = 0xAA;
    pkt[1] = (uint8_t)(id & 0x3F);
    memcpy(&pkt[2], payload, 12);
    uint16_t crc = fd_calc_crc(pkt);
    pkt[14] = (uint8_t)(crc & 0xFF);
    pkt[15] = (uint8_t)((crc >> 8) & 0xFF);

    struct os_mbuf *om = ble_hs_mbuf_from_flat(pkt, sizeof(pkt));
    if (!om) return;
    ble_gatts_notify_custom(conn, s_val_fd, om);
}

static void fd_notify_burst(uint16_t conn)
{
    uint8_t p[12];

    // 1) id=0 -> 0xE2 (gear, rev, park, raw_rpm)
    memset(p, 0, sizeof(p));
    uint8_t flags = (uint8_t)(((s_sim.gear - 1) & 0x03) << 2);
    if (s_sim.rev)  flags |= (1 << 4);
    if (s_sim.park) flags |= (1 << 5);
    p[0] = flags;
    put_le16(p, 6, (uint16_t)(int16_t)(s_sim.rpm * 20));
    fd_send_packet(conn, 0, p);

    // 2) id=1 -> 0xE8 (volt*10, cur*4)
    memset(p, 0, sizeof(p));
    put_le16(p, 0, (uint16_t)lroundf(s_sim.volt * 10.0f));
    put_le16(p, 4, (uint16_t)(int16_t)lroundf(s_sim.cur * 4.0f));
    fd_send_packet(conn, 1, p);

    // 3) id=51 -> 0xD6 (ctrl_temp)
    memset(p, 0, sizeof(p));
    put_le16(p, 10, (uint16_t)(int16_t)s_sim.ctrl_temp);
    fd_send_packet(conn, 51, p);

    // 4) id=53 -> 0xF4 (mot_temp, soc)
    memset(p, 0, sizeof(p));
    put_le16(p, 0, (uint16_t)(int16_t)s_sim.mot_temp);
    p[3] = (uint8_t)s_sim.soc;
    fd_send_packet(conn, 53, p);
}

// ============================================================================
//  GATT Server: Service 0xFFE0 -> Characteristic 0xFFEC (Fardriver)
// ============================================================================
static int gatt_access_fd(uint16_t, uint16_t, struct ble_gatt_access_ctxt *, void *)
{
    return 0;
}

static const ble_uuid16_t UUID_SVC = BLE_UUID16_INIT(0xFFE0);
static const ble_uuid16_t UUID_FD  = BLE_UUID16_INIT(0xFFEC);

static const struct ble_gatt_chr_def s_gatt_chrs[] = {
    {
        .uuid         = &UUID_FD.u,
        .access_cb    = gatt_access_fd,
        .arg          = nullptr,
        .descriptors  = nullptr,
        .flags        = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_NOTIFY,
        .min_key_size = 0,
        .val_handle   = &s_val_fd,
        .cpfd         = nullptr,
    },
    {},
};

static const struct ble_gatt_svc_def s_gatt_svcs[] = {
    {
        .type            = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid            = &UUID_SVC.u,
        .includes        = nullptr,
        .characteristics = s_gatt_chrs,
    },
    {},
};

// ============================================================================
//  Legacy BLE Advertising ("CONTROLDM164" + Service 0xFFE0)
// ============================================================================
static int gap_event(struct ble_gap_event *ev, void *);

static void start_adv_fd()
{
    struct ble_hs_adv_fields fields = {};
    fields.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    fields.uuids16 = &UUID_SVC;
    fields.num_uuids16 = 1;
    fields.uuids16_is_complete = 1;

    const char *name = "CONTROLDM164";
    fields.name = (uint8_t *)name;
    fields.name_len = (uint8_t)strlen(name);
    fields.name_is_complete = 1;

    int rc = ble_gap_adv_set_fields(&fields);
    if (rc != 0) {
        ESP_LOGE(TAG, "ble_gap_adv_set_fields gagal rc=%d", rc);
        return;
    }

    struct ble_gap_adv_params adv_params = {};
    adv_params.conn_mode = BLE_GAP_CONN_MODE_UND;
    adv_params.disc_mode = BLE_GAP_DISC_MODE_GEN;
    adv_params.itvl_min  = 0x0040; // 40 ms
    adv_params.itvl_max  = 0x0060; // 60 ms

    rc = ble_gap_adv_start(s_own_addr_type, nullptr, BLE_HS_FOREVER, &adv_params, gap_event, nullptr);
    if (rc == 0) {
        ESP_LOGI(TAG, "[ADV ON] CONTROLDM164 (Service 0xFFE0) menunggu ESP32-S3 Telemetry...");
    } else {
        ESP_LOGE(TAG, "ble_gap_adv_start gagal rc=%d", rc);
    }
}

static int gap_event(struct ble_gap_event *ev, void *)
{
    switch (ev->type) {
    case BLE_GAP_EVENT_CONNECT:
        if (ev->connect.status == 0) {
            s_conn   = ev->connect.conn_handle;
            s_sub_fd = false;
            ESP_LOGI(TAG, "[TERHUBUNG] Telemetry terhubung ke Dummy Fardriver (conn=%u)", s_conn);
        } else {
            start_adv_fd();
        }
        break;

    case BLE_GAP_EVENT_DISCONNECT:
        ESP_LOGW(TAG, "[TERPUTUS] Telemetry putus (reason=%d), menyalakan iklan ulang...", ev->disconnect.reason);
        s_conn   = BLE_HS_CONN_HANDLE_NONE;
        s_sub_fd = false;
        start_adv_fd();
        break;

    case BLE_GAP_EVENT_SUBSCRIBE:
        if (ev->subscribe.attr_handle == s_val_fd) {
            s_sub_fd = (ev->subscribe.cur_notify != 0);
            ESP_LOGI(TAG, "[FARDRIVER] Notify %s", s_sub_fd ? "AKTIF" : "NONAKTIF");
        }
        break;

    default:
        break;
    }
    return 0;
}

static void on_sync()
{
    ble_hs_util_ensure_addr(0);
    ble_hs_id_infer_auto(0, &s_own_addr_type);
    s_synced = true;
    start_adv_fd();
}

static void on_reset(int reason)
{
    s_synced = false;
    s_conn   = BLE_HS_CONN_HANDLE_NONE;
    s_sub_fd = false;
    ESP_LOGW(TAG, "NimBLE reset: %d", reason);
}

static void host_task(void *)
{
    nimble_port_run();
    nimble_port_freertos_deinit();
}

static void sim_task(void *)
{
    uint32_t last_log = 0;

    while (true) {
        uint32_t now = now_ms();
        sim_update(now / 1000.0f);

        uint16_t ch = s_conn;
        if (ch != BLE_HS_CONN_HANDLE_NONE && s_sub_fd) {
            fd_notify_burst(ch);
        }

        if (now - last_log >= 2500) {
            last_log = now;
            ESP_LOGI(TAG, "[%s] Status=%s | V=%.1fV | I=%.1fA | P=%.0fW | Spd=%.1fkm/h | RPM=%d | G=%d%s%s | Tc=%dC Tm=%dC",
                     s_sim.phase,
                     (s_conn != BLE_HS_CONN_HANDLE_NONE && s_sub_fd) ? "STREAMING" : "ADVERTISING",
                     s_sim.volt, s_sim.cur, s_sim.volt * s_sim.cur,
                     s_sim.speed, s_sim.rpm, s_sim.gear,
                     s_sim.rev ? "(R)" : "", s_sim.park ? "(P)" : "",
                     s_sim.ctrl_temp, s_sim.mot_temp);
        }

        vTaskDelay(pdMS_TO_TICKS(200)); // 5 Hz realtime sinkron dengan PUBLISH_TEL_MS=200ms
    }
}

extern "C" void app_main(void)
{
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    ESP_LOGI(TAG, "=== BOARD 2 (ESP32-C3 Mini): Dedicated Dummy Fardriver [CONTROLDM164] ===");
    ESP_ERROR_CHECK(nimble_port_init());

    ble_svc_gap_init();
    ble_svc_gatt_init();
    ble_svc_gap_device_name_set("CONTROLDM164");
    ESP_ERROR_CHECK(ble_gatts_count_cfg(s_gatt_svcs));
    ESP_ERROR_CHECK(ble_gatts_add_svcs(s_gatt_svcs));

    ble_hs_cfg.sync_cb  = on_sync;
    ble_hs_cfg.reset_cb = on_reset;
    esp_log_level_set("NimBLE", ESP_LOG_WARN);

    nimble_port_freertos_init(host_task);
    xTaskCreate(sim_task, "sim_fd", 4096, nullptr, 5, nullptr);
}
