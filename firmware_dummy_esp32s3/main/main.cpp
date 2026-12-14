// ============================================================================
//  BOARD 1 (ESP32-S3): Dedicated Dummy JK BMS Simulator ("JK-BD6A20S10P")
//  MAC Virtual: C8:47:8C:E8:D7:41 (sama persis dengan JK_BMS_MAC di Telemetry)
//  Service    : 0xFFE0 | Characteristic: 0xFFE1 (Notify + Write No Rsp / Write)
//  Protokol   : Membalas CMD 0x97 (DevInfo 0x03) & CMD 0x96 (CellData 0x02, 300B)
//
//  Dipasangkan dengan Board 2 (ESP32-C3 Mini) sebagai Dummy Fardriver agar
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

static const char *TAG = "DUMMY_BMS_S3";

static constexpr uint8_t ADV_INST = 0;

// MAC JK BMS tetap: C8:47:8C:E8:D7:41 (little-endian untuk ble_addr_t)
static const ble_addr_t ADDR_JK = {
    .type = BLE_ADDR_RANDOM,
    .val  = {0x41, 0xD7, 0xE8, 0x8C, 0x47, 0xC8},
};

static uint16_t          s_val_jk       = 0;
static volatile uint16_t s_conn         = BLE_HS_CONN_HANDLE_NONE;
static volatile bool     s_sub_jk       = false;
static volatile bool     s_jk_want_info = false;
static volatile bool     s_jk_want_data = false;
static volatile bool     s_synced       = false;

static inline uint32_t now_ms() { return (uint32_t)(esp_timer_get_time() / 1000); }

// ============================================================================
//  Model Simulasi Baterai 20S NCM 55Ah (sinkron 60 dtk/siklus dengan Board C3)
// ============================================================================
struct BmsSim {
    const char *phase;
    float    bms_volt;
    float    bms_cur;      // negatif = discharge, positif = regen/charge
    int      bms_soc;
    float    bms_rem_ah;
    float    bms_cap_ah;
    float    bms_bal_cur;
    bool     bms_chg_on;
    bool     bms_dsg_on;
    bool     bms_bal_on;
    float    bms_t_mosfet;
    float    bms_t1;
    float    bms_t2;
    uint16_t cells[20];
    uint16_t cell_min;
    uint16_t cell_max;
};

static BmsSim s_sim = {};

static const int8_t CELL_OFFSETS[20] = {
    +4, -3, +8, +1, -6, +2, +11, -4, +5, -2,
    -9, +3, +6, -1, +9, -5, +2, +7, -8, +4
};

static inline void put_le16(uint8_t *d, int o, uint16_t v)
{
    d[o]     = (uint8_t)(v & 0xFF);
    d[o + 1] = (uint8_t)((v >> 8) & 0xFF);
}

static inline void put_le32(uint8_t *d, int o, uint32_t v)
{
    d[o]     = (uint8_t)(v & 0xFF);
    d[o + 1] = (uint8_t)((v >> 8) & 0xFF);
    d[o + 2] = (uint8_t)((v >> 16) & 0xFF);
    d[o + 3] = (uint8_t)((v >> 24) & 0xFF);
}

static void sim_update(float t_sec)
{
    float c = fmodf(t_sec, 60.0f);
    float soc_wave = 82.0f + 10.0f * sinf(t_sec * 0.015f);

    float target_cur = 0.0f;
    const char *phase = "IDLE";

    if (c < 6.0f) {
        phase = "PARKIR";
        target_cur = 0.0f;
    } else if (c < 26.0f) {
        phase = "AKSELERASI";
        float u = (c - 6.0f) / 20.0f;
        target_cur = 12.0f + 68.0f * sinf(u * 2.4f) + 3.0f * sinf(t_sec * 3.0f);
        if (target_cur < 5.0f) target_cur = 5.0f;
    } else if (c < 42.0f) {
        phase = "CRUISE";
        float u = (c - 26.0f) / 16.0f;
        target_cur = 22.0f + 5.0f * sinf(u * 6.283f);
    } else if (c < 52.0f) {
        phase = "REGEN / REM";
        float u = (c - 42.0f) / 10.0f;
        target_cur = -16.0f * sinf(u * 3.14159f);
    } else if (c < 58.0f) {
        phase = "MUNDUR (R)";
        target_cur = 6.5f;
    } else {
        phase = "BERHENTI";
        target_cur = 0.0f;
    }

    float ocv_cell = 3.55f + (soc_wave / 100.0f) * 0.60f;
    float pack_v   = ocv_cell * 20.0f - target_cur * 0.045f;
    if (pack_v < 62.0f) pack_v = 62.0f;
    if (pack_v > 84.0f) pack_v = 84.0f;

    float load_factor = fabsf(target_cur) / 80.0f;
    static float mos_t = 33.0f;
    mos_t += ((31.0f + 14.0f * load_factor) - mos_t) * 0.02f;

    s_sim.phase        = phase;
    s_sim.bms_cur      = -target_cur - 0.18f;
    s_sim.bms_soc      = (int)lroundf(soc_wave);
    s_sim.bms_cap_ah   = 55.0f;
    s_sim.bms_rem_ah   = s_sim.bms_cap_ah * (soc_wave / 100.0f);
    s_sim.bms_t_mosfet = mos_t;
    s_sim.bms_t1       = 31.5f + 3.5f * load_factor;
    s_sim.bms_t2       = 30.8f + 3.0f * load_factor;
    s_sim.bms_chg_on   = true;
    s_sim.bms_dsg_on   = true;

    uint32_t sum_mv = 0;
    uint16_t mn = 0xFFFF, mx = 0;
    float avg_cell_mv = (pack_v * 1000.0f) / 20.0f;
    for (int i = 0; i < 20; i++) {
        float jitter = 2.0f * sinf(t_sec * 1.3f + i * 0.7f);
        int mv = (int)lroundf(avg_cell_mv + CELL_OFFSETS[i] + jitter);
        if (mv < 3000) mv = 3000;
        if (mv > 4200) mv = 4200;
        s_sim.cells[i] = (uint16_t)mv;
        sum_mv += (uint16_t)mv;
        if (mv < mn) mn = (uint16_t)mv;
        if (mv > mx) mx = (uint16_t)mv;
    }
    s_sim.bms_volt    = sum_mv / 1000.0f;
    s_sim.cell_min    = mn;
    s_sim.cell_max    = mx;
    s_sim.bms_bal_on  = ((mx - mn) >= 15);
    s_sim.bms_bal_cur = s_sim.bms_bal_on ? -0.485f : 0.0f;
}

// ============================================================================
//  Pembuat Frame Protokol JK BMS (300 byte, JK02 32S layout, shift = 32)
// ============================================================================
static void jk_build_devinfo_frame(uint8_t out[300])
{
    memset(out, 0, 300);
    out[0] = 0x55; out[1] = 0xAA; out[2] = 0xEB; out[3] = 0x90;
    out[4] = 0x03;
    memcpy(&out[6], "JK-BD6A20S10P", 13);
    uint8_t sum = 0;
    for (int i = 0; i < 299; i++) sum += out[i];
    out[299] = sum;
}

static void jk_build_cell_frame(uint8_t out[300])
{
    memset(out, 0, 300);
    out[0] = 0x55; out[1] = 0xAA; out[2] = 0xEB; out[3] = 0x90;
    out[4] = 0x02;

    uint32_t sum_mv = 0;
    for (int i = 0; i < 20; i++) {
        put_le16(out, 6 + i * 2, s_sim.cells[i]);
        sum_mv += s_sim.cells[i];
    }

    constexpr int S = 32;
    put_le16(out, 112 + S, (uint16_t)(int16_t)lroundf(s_sim.bms_t_mosfet * 10.0f));
    put_le32(out, 118 + S, sum_mv);
    put_le32(out, 126 + S, (uint32_t)(int32_t)lroundf(s_sim.bms_cur * 1000.0f));
    put_le16(out, 130 + S, (uint16_t)(int16_t)lroundf(s_sim.bms_t1 * 10.0f));
    put_le16(out, 132 + S, (uint16_t)(int16_t)lroundf(s_sim.bms_t2 * 10.0f));
    put_le16(out, 138 + S, (uint16_t)(int16_t)lroundf(s_sim.bms_bal_cur * 1000.0f));
    out[140 + S] = s_sim.bms_bal_on ? 1 : 0;
    out[141 + S] = (uint8_t)s_sim.bms_soc;
    put_le32(out, 142 + S, (uint32_t)lroundf(s_sim.bms_rem_ah * 1000.0f));
    put_le32(out, 146 + S, (uint32_t)lroundf(s_sim.bms_cap_ah * 1000.0f));
    out[166 + S] = s_sim.bms_chg_on ? 1 : 0;
    out[167 + S] = s_sim.bms_dsg_on ? 1 : 0;

    uint8_t sum = 0;
    for (int i = 0; i < 299; i++) sum += out[i];
    out[299] = sum;
}

static void jk_notify_300(uint16_t conn, const uint8_t frame[300])
{
    uint16_t mtu = ble_att_mtu(conn);
    uint16_t chunk = (mtu > 23) ? (uint16_t)(mtu - 3) : 20;
    if (chunk > 180) chunk = 180;

    for (uint16_t off = 0; off < 300; off += chunk) {
        if (s_conn != conn || !s_sub_jk) return;
        uint16_t n = (300 - off < chunk) ? (uint16_t)(300 - off) : chunk;
        struct os_mbuf *om = ble_hs_mbuf_from_flat(&frame[off], n);
        if (!om) return;
        if (ble_gatts_notify_custom(conn, s_val_jk, om) != 0) return;
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

// ============================================================================
//  GATT Server: Service 0xFFE0 -> Characteristic 0xFFE1 (JK BMS)
// ============================================================================
static int gatt_access_jk(uint16_t, uint16_t, struct ble_gatt_access_ctxt *ctxt, void *)
{
    if (ctxt->op == BLE_GATT_ACCESS_OP_WRITE_CHR) {
        uint8_t cmd[24];
        uint16_t len = OS_MBUF_PKTLEN(ctxt->om);
        if (len > sizeof(cmd)) len = sizeof(cmd);
        if (os_mbuf_copydata(ctxt->om, 0, len, cmd) == 0 && len >= 5) {
            if (cmd[0] == 0xAA && cmd[1] == 0x55 && cmd[2] == 0x90 && cmd[3] == 0xEB) {
                if (cmd[4] == 0x97) s_jk_want_info = true;
                else if (cmd[4] == 0x96) s_jk_want_data = true;
            }
        }
    }
    return 0;
}

static const ble_uuid16_t UUID_SVC = BLE_UUID16_INIT(0xFFE0);
static const ble_uuid16_t UUID_JK  = BLE_UUID16_INIT(0xFFE1);

static const struct ble_gatt_chr_def s_gatt_chrs[] = {
    {
        .uuid         = &UUID_JK.u,
        .access_cb    = gatt_access_jk,
        .arg          = nullptr,
        .descriptors  = nullptr,
        .flags        = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_WRITE |
                        BLE_GATT_CHR_F_WRITE_NO_RSP | BLE_GATT_CHR_F_NOTIFY,
        .min_key_size = 0,
        .val_handle   = &s_val_jk,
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
//  Advertising JK BMS (MAC C8:47:8C:E8:D7:41)
// ============================================================================
static int gap_event(struct ble_gap_event *ev, void *);

static void start_adv_jk()
{
    struct ble_gap_ext_adv_params params = {};
    params.connectable   = 1;
    params.scannable     = 1;
    params.legacy_pdu    = 1;
    params.own_addr_type = BLE_OWN_ADDR_RANDOM;
    params.primary_phy   = BLE_HCI_LE_PHY_1M;
    params.secondary_phy = BLE_HCI_LE_PHY_1M;
    params.itvl_min      = 0x0040; // 40 ms
    params.itvl_max      = 0x0060; // 60 ms
    params.sid           = ADV_INST;

    if (ble_gap_ext_adv_configure(ADV_INST, &params, nullptr, gap_event, nullptr) != 0) return;
    if (ble_gap_ext_adv_set_addr(ADV_INST, &ADDR_JK) != 0) return;

    const char *name = "JK-BD6A20S10P";
    uint8_t adv_raw[31];
    size_t pos = 0;
    adv_raw[pos++] = 2;
    adv_raw[pos++] = BLE_HS_ADV_TYPE_FLAGS;
    adv_raw[pos++] = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    adv_raw[pos++] = 3;
    adv_raw[pos++] = BLE_HS_ADV_TYPE_COMP_UUIDS16;
    adv_raw[pos++] = 0xE0;
    adv_raw[pos++] = 0xFF;
    size_t nlen = strlen(name);
    adv_raw[pos++] = (uint8_t)(1 + nlen);
    adv_raw[pos++] = BLE_HS_ADV_TYPE_COMP_NAME;
    memcpy(&adv_raw[pos], name, nlen);
    pos += nlen;

    struct os_mbuf *om = ble_hs_mbuf_from_flat(adv_raw, pos);
    if (!om) return;
    if (ble_gap_ext_adv_set_data(ADV_INST, om) != 0) return;

    if (ble_gap_ext_adv_start(ADV_INST, 0, 0) == 0) {
        ESP_LOGI(TAG, "[ADV ON] JK-BD6A20S10P [C8:47:8C:E8:D7:41] menunggu ESP32-S3 Telemetry...");
    }
}

static int gap_event(struct ble_gap_event *ev, void *)
{
    switch (ev->type) {
    case BLE_GAP_EVENT_CONNECT:
        if (ev->connect.status == 0) {
            s_conn   = ev->connect.conn_handle;
            s_sub_jk = false;
            ESP_LOGI(TAG, "[TERHUBUNG] Telemetry terhubung ke Dummy JK BMS (conn=%u)", s_conn);
        } else {
            start_adv_jk();
        }
        break;

    case BLE_GAP_EVENT_DISCONNECT:
        ESP_LOGW(TAG, "[TERPUTUS] Telemetry putus (reason=%d), menyalakan iklan ulang...", ev->disconnect.reason);
        s_conn   = BLE_HS_CONN_HANDLE_NONE;
        s_sub_jk = false;
        start_adv_jk();
        break;

    case BLE_GAP_EVENT_SUBSCRIBE:
        if (ev->subscribe.attr_handle == s_val_jk) {
            s_sub_jk = (ev->subscribe.cur_notify != 0);
            ESP_LOGI(TAG, "[JK BMS] Notify %s", s_sub_jk ? "AKTIF" : "NONAKTIF");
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
    s_synced = true;
    start_adv_jk();
}

static void on_reset(int reason)
{
    s_synced = false;
    s_conn   = BLE_HS_CONN_HANDLE_NONE;
    s_sub_jk = false;
    ESP_LOGW(TAG, "NimBLE reset: %d", reason);
}

static void host_task(void *)
{
    nimble_port_run();
    nimble_port_freertos_deinit();
}

static void sim_task(void *)
{
    uint32_t last_log  = 0;
    uint32_t last_auto = 0;
    uint8_t  frame[300];

    while (true) {
        uint32_t now = now_ms();
        sim_update(now / 1000.0f);

        uint16_t ch = s_conn;
        if (ch != BLE_HS_CONN_HANDLE_NONE && s_sub_jk) {
            if (s_jk_want_info) {
                s_jk_want_info = false;
                jk_build_devinfo_frame(frame);
                jk_notify_300(ch, frame);
            }
            if (s_jk_want_data || (now - last_auto >= 1000)) {
                s_jk_want_data = false;
                last_auto      = now;
                jk_build_cell_frame(frame);
                jk_notify_300(ch, frame);
            }
        }

        if (now - last_log >= 2500) {
            last_log = now;
            ESP_LOGI(TAG, "[%s] Status=%s | V=%.2fV | I=%.2fA | SOC=%d%% (%.1f/%.1fAh) | Bal=%.3fA | 20 Sel (%u..%u mV, dV=%u mV)",
                     s_sim.phase,
                     (s_conn != BLE_HS_CONN_HANDLE_NONE && s_sub_jk) ? "STREAMING" : "ADVERTISING",
                     s_sim.bms_volt, s_sim.bms_cur, s_sim.bms_soc, s_sim.bms_rem_ah, s_sim.bms_cap_ah,
                     s_sim.bms_bal_cur, s_sim.cell_min, s_sim.cell_max, (unsigned)(s_sim.cell_max - s_sim.cell_min));
        }

        vTaskDelay(pdMS_TO_TICKS(100));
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

    ESP_LOGI(TAG, "=== BOARD 1 (ESP32-S3): Dedicated Dummy JK BMS [C8:47:8C:E8:D7:41] ===");
    ESP_ERROR_CHECK(nimble_port_init());

    ble_svc_gap_init();
    ble_svc_gatt_init();
    ESP_ERROR_CHECK(ble_gatts_count_cfg(s_gatt_svcs));
    ESP_ERROR_CHECK(ble_gatts_add_svcs(s_gatt_svcs));

    ble_hs_cfg.sync_cb  = on_sync;
    ble_hs_cfg.reset_cb = on_reset;
    esp_log_level_set("NimBLE", ESP_LOG_WARN);

    nimble_port_freertos_init(host_task);
    xTaskCreate(sim_task, "sim_bms", 4096, nullptr, 5, nullptr);
}
