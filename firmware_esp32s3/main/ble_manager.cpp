// ============================================================================
//  Dual BLE Client (NimBLE native): JK BMS B2A24S20P + Fardriver controller
// ============================================================================
#include "ble_manager.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "host/util/util.h"

#include "app_config.h"
#include "shared_data.h"

static const char *TAG = "BLE";

enum Role { ROLE_JK = 0, ROLE_FD = 1, ROLE_COUNT };

struct Link {
    uint8_t    role;
    uint16_t   conn;
    uint16_t   svc_start, svc_end;
    uint16_t   notify_handle, notify_end, write_handle, cccd_handle;
    bool       ready, terminating, got_devinfo, retried_init;
    ble_addr_t peer_addr;
    uint8_t    buf[320];
    uint16_t   len;
    uint32_t   last_poll, last_rx;
};

struct Cand {                       // kandidat perangkat hasil scan
    bool       used, ffe0, jk, fd_mac, not_fd, named, scan_rsp, logged;
    uint8_t    n;
    uint32_t   cooldown_until;
    char       name[32];
    ble_addr_t addr;
};

static Link                 links[ROLE_COUNT];
static Cand                 cands[24];
static struct ble_npl_event s_poll_ev = {};
static volatile bool        s_enabled = true;
static volatile bool        s_synced = false;
static bool                 s_scanning = false, s_connecting = false;
static int                  s_conn_role = -1;
static uint32_t             s_conn_t0 = 0, s_last_report = 0, s_last_bg_scan = 0;
static uint8_t              s_own_addr_type;
static uint8_t              s_jk_mac[6], s_fd_mac[6];
static bool                 s_jk_mac_set = false, s_fd_mac_set = false;

static const ble_uuid16_t UUID_SVC  = BLE_UUID16_INIT(0xFFE0);
static const ble_uuid16_t UUID_JK   = BLE_UUID16_INIT(0xFFE1);   // JK BMS notify + write
static const ble_uuid16_t UUID_JK2  = BLE_UUID16_INIT(0xFFE2);   // JK BMS fallback write
static const ble_uuid16_t UUID_FD   = BLE_UUID16_INIT(0xFFEC);   // Fardriver notify

// Perintah JK BMS (20 byte)
static const uint8_t JK_CMD_INIT[20] = {0xAA,0x55,0x90,0xEB,0x97,0x00,0,0,0,0,0,0,0,0,0,0,0,0,0,0x11};
static const uint8_t JK_CMD_POLL[20] = {0xAA,0x55,0x90,0xEB,0x96,0x00,0,0,0,0,0,0,0,0,0,0,0,0,0,0x10};

// Tabel alamat memori Fardriver
static const uint8_t flash_read_addr[55] = {
    0xE2,0xE8,0xEE,0xE4,0x06,0x0C,0x12, 0xE2,0xE8,0xEE,0x18,0x1E,0x24,0x2A,
    0xE2,0xE8,0xEE,0x30,0x5D,0x63,0x69, 0xE2,0xE8,0xEE,0x7C,0x82,0x88,0x8E,
    0xE2,0xE8,0xEE,0x94,0x9A,0xA0,0xA6, 0xE2,0xE8,0xEE,0xAC,0xB2,0xB8,0xBE,
    0xE2,0xE8,0xEE,0xC4,0xCA,0xD0,      0xE2,0xE8,0xEE,0xD6,0xDC,0xF4,0xFA};

static inline uint32_t now_ms() { return (uint32_t)(esp_timer_get_time() / 1000); }
static inline uint16_t le16(const uint8_t *d, int o) { return (uint16_t)(d[o] | (d[o + 1] << 8)); }
static inline uint32_t le32(const uint8_t *d, int o)
{
    return (uint32_t)d[o] | ((uint32_t)d[o + 1] << 8) | ((uint32_t)d[o + 2] << 16) | ((uint32_t)d[o + 3] << 24);
}

static void fmt_mac(const ble_addr_t *a, char out[18])
{
    snprintf(out, 18, "%02X:%02X:%02X:%02X:%02X:%02X",
             a->val[5], a->val[4], a->val[3], a->val[2], a->val[1], a->val[0]);
}

static void reset_link(Link &l, uint8_t role)
{
    memset(&l, 0, sizeof(l));
    l.role = role;
    l.conn = BLE_HS_CONN_HANDLE_NONE;
}

// ============================================================================
//  PARSER JK BMS
// ============================================================================
static void jk_process_frame(const uint8_t *d)
{
    uint8_t sum = 0;
    for (int i = 0; i < 299; i++) sum += d[i];
    if (sum != d[299] || d[4] != 0x02) return;

    uint16_t cells[24];
    uint8_t  n = 0;
    uint32_t sum_mv = 0;
    uint16_t mn = 0xFFFF, mx = 0;
    for (int i = 0; i < 24; i++) {
        uint16_t v = le16(d, 6 + i * 2);
        cells[i] = v;
        if (v > 0) {
            n++; sum_mv += v;
            if (v < mn) mn = v;
            if (v > mx) mx = v;
        }
    }
    if (n == 0) return;

    // Auto-detect layout JK02: 24S (shift 0) atau 32S (shift 32)
    long d0 = labs((long)sum_mv - (long)le32(d, 118));
    long d1 = labs((long)sum_mv - (long)le32(d, 150));
    int  shift = (d0 <= d1) ? 0 : 32;

    float pack_volt = le32(d, 118 + shift) / 1000.0f;
    float pack_cur  = (int32_t)le32(d, 126 + shift) / 1000.0f;
    float t_mosfet  = (int16_t)le16(d, (shift == 0 ? 134 : 112) + shift) / 10.0f;
    float t1        = (int16_t)le16(d, 130 + shift) / 10.0f;
    float t2        = (int16_t)le16(d, 132 + shift) / 10.0f;
    float bal_cur   = (int16_t)le16(d, 138 + shift) / 1000.0f;
    bool  bal_on    = (d[140 + shift] != 0);
    int   soc       = d[141 + shift];
    float rem_ah    = le32(d, 142 + shift) / 1000.0f;
    float cap_ah    = le32(d, 146 + shift) / 1000.0f;
    bool  chg_on    = (d[166 + shift] != 0);
    bool  dsg_on    = (d[167 + shift] != 0);

    portENTER_CRITICAL(&g_mux);
    g_data.bms_volt = pack_volt;   g_data.bms_cur = pack_cur;
    g_data.bms_t_mosfet = t_mosfet; g_data.bms_t1 = t1; g_data.bms_t2 = t2;
    g_data.bms_soc = soc;
    g_data.bms_rem_ah = rem_ah;    g_data.bms_cap_ah = cap_ah;
    g_data.bms_bal_cur = bal_cur;
    g_data.bms_chg_on = chg_on;    g_data.bms_dsg_on = dsg_on; g_data.bms_bal_on = bal_on;
    g_data.cell_count = n;
    memcpy(g_data.cells, cells, sizeof(cells));
    g_data.cell_min = mn; g_data.cell_max = mx; g_data.cell_delta = mx - mn;
    g_data.t_jk = now_ms();
    portEXIT_CRITICAL(&g_mux);
}

// Byte-stream sync parser: mencari header 55 AA EB 90 di posisi byte mana pun
// lalu merakit tepat 300 byte agar tidak pernah gagal meski ukuran MTU/chunk berubah
// atau BMS mengirim 320 byte (300 byte frame + 20 byte trailer).
static void jk_on_notify(Link *l, const uint8_t *p, uint16_t n)
{
    static const uint8_t HDR[4] = {0x55, 0xAA, 0xEB, 0x90};
    for (uint16_t i = 0; i < n; i++) {
        uint8_t b = p[i];
        if (l->len < 4) {
            if (b == HDR[l->len]) {
                l->buf[l->len++] = b;
            } else if (b == HDR[0]) {
                l->buf[0] = b;
                l->len = 1;
            } else {
                l->len = 0;
            }
            continue;
        }

        // Jika di tengah pengumpulan tiba-tiba muncul header baru (frame sebelumnya terpotong), resync
        l->buf[l->len++] = b;
        if (l->len >= 8 &&
            l->buf[l->len - 4] == 0x55 && l->buf[l->len - 3] == 0xAA &&
            l->buf[l->len - 2] == 0xEB && l->buf[l->len - 1] == 0x90) {
            memcpy(l->buf, HDR, 4);
            l->len = 4;
            continue;
        }

        if (l->len == 300) {
            if (l->buf[4] == 0x03 && !l->got_devinfo) {
                l->got_devinfo = true;
                ESP_LOGI(TAG, "[JK BMS] Paket info perangkat (0x03) diterima, meminta data sel (0x96)...");
                ble_gattc_write_no_rsp_flat(l->conn, l->write_handle, JK_CMD_POLL, sizeof(JK_CMD_POLL));
            }
            jk_process_frame(l->buf);
            l->len = 0;
        }
    }
}

// ============================================================================
//  PARSER FARDRIVER
// ============================================================================
static bool fd_verify_crc(const uint8_t *d, uint16_t len)
{
    if (len != 16) return false;
    uint16_t crc = 0x7F3C;
    for (int i = 0; i < 14; i++) {
        crc ^= d[i];
        for (int j = 0; j < 8; j++) crc = (crc & 1) ? (crc >> 1) ^ 0xA001 : crc >> 1;
    }
    return crc == (uint16_t)((d[15] << 8) | d[14]);
}

static void fd_on_notify(const uint8_t *packet, uint16_t len)
{
    // Keadaan terakhir (hanya diakses dari host task NimBLE)
    static int16_t raw_rpm = 0;
    static float   volt = 0, cur = 0;
    static int     gear = 1, ctrl_t = 0, mot_t = 0, soc = 0;
    static bool    rev = false, park = false;

    if (!fd_verify_crc(packet, len)) return;
    uint8_t id = packet[1] & 0x3F;
    if (id >= sizeof(flash_read_addr)) return;
    const uint8_t *p = &packet[2];

    switch (flash_read_addr[id]) {
    case 0xE2:
        gear    = ((p[0] >> 2) & 0x03) + 1;
        rev     = (p[0] & (1 << 4)) != 0;
        park    = (p[0] & (1 << 5)) != 0;
        raw_rpm = (int16_t)((p[7] << 8) | p[6]);
        break;
    case 0xE8: {
        float v = (uint16_t)((p[1] << 8) | p[0]) / 10.0f;
        if (v >= 0 && v <= 100.0f) volt = v;
        float a = (int16_t)((p[5] << 8) | p[4]) / 4.0f;
        if (a >= -100.0f && a <= 300.0f) cur = a;
        break;
    }
    case 0xD6: {
        int t = (int16_t)((p[11] << 8) | p[10]);
        if (t > -20 && t < 100) ctrl_t = t;
        break;
    }
    case 0xF4: {
        int t = (int16_t)((p[1] << 8) | p[0]);
        if (t > -20 && t < 200) mot_t = t;
        soc = p[3];
        break;
    }
    default: break;
    }

    int   rpm   = (raw_rpm < 0 ? 0 : raw_rpm) / FD_MOTOR_POLE_PAIRS;
    float speed = rpm * FD_WHEEL_CIRC_M * 60.0f / 1000.0f;

    portENTER_CRITICAL(&g_mux);
    g_data.fd_volt = volt; g_data.fd_cur = cur; g_data.fd_power = volt * cur;
    g_data.fd_rpm = rpm;   g_data.fd_speed = speed;
    g_data.gear = gear;    g_data.is_reverse = rev; g_data.is_parking = park;
    g_data.ctrl_temp = ctrl_t; g_data.mot_temp = mot_t; g_data.fd_soc = soc;
    g_data.t_fd = now_ms();
    portEXIT_CRITICAL(&g_mux);
}

// ============================================================================
//  GATT discovery -> subscribe CCCD
// ============================================================================
static int gap_event(struct ble_gap_event *ev, void *arg);

static void drop_link(uint16_t conn) { ble_gap_terminate(conn, BLE_ERR_REM_USER_CONN_TERM); }
static void mark_not_fd(const ble_addr_t *a);

static int write_cb(uint16_t ch, const struct ble_gatt_error *err, struct ble_gatt_attr *, void *arg)
{
    Link *l = (Link *)arg;
    if (err->status != 0) {
        ESP_LOGW(TAG, "[GAGAL] Gagal mengaktifkan CCCD notify pada %s (status=%d)",
                 l->role == ROLE_JK ? "JK BMS" : "Fardriver", err->status);
        drop_link(ch);
        return 0;
    }
    l->ready = true;
    l->last_poll = now_ms();
    l->last_rx = l->last_poll;
    l->retried_init = false;
    ESP_LOGI(TAG, "[SIAP] %s notify aktif (notify_h=0x%04X, write_h=0x%04X)",
             l->role == ROLE_JK ? "JK BMS" : "Fardriver", l->notify_handle, l->write_handle);
    if (l->role == ROLE_JK)
        ble_gattc_write_no_rsp_flat(ch, l->write_handle, JK_CMD_INIT, sizeof(JK_CMD_INIT));
    return 0;
}

static int dsc_cb(uint16_t ch, const struct ble_gatt_error *err, uint16_t, const struct ble_gatt_dsc *dsc, void *arg)
{
    Link *l = (Link *)arg;
    if (err->status == 0) {
        if (!l->cccd_handle && ble_uuid_u16(&dsc->uuid.u) == 0x2902) l->cccd_handle = dsc->handle;
        return 0;
    }
    if (err->status == BLE_HS_EDONE && l->cccd_handle) {
        const uint8_t on[2] = {0x01, 0x00};
        if (ble_gattc_write_flat(ch, l->cccd_handle, on, 2, write_cb, l) != 0) drop_link(ch);
        return 0;
    }
    ESP_LOGW(TAG, "[GAGAL] Descriptor CCCD 0x2902 tidak ditemukan pada %s",
             l->role == ROLE_JK ? "JK BMS" : "Fardriver");
    drop_link(ch);
    return 0;
}

static int chr_cb(uint16_t ch, const struct ble_gatt_error *err, const struct ble_gatt_chr *chr, void *arg)
{
    Link *l = (Link *)arg;
    const ble_uuid_t *want = (l->role == ROLE_JK) ? &UUID_JK.u : &UUID_FD.u;
    if (err->status == 0) {
        if (l->notify_handle && chr->def_handle > l->notify_handle && chr->def_handle - 1 < l->notify_end) {
            l->notify_end = chr->def_handle - 1;
        }
        if (ble_uuid_cmp(&chr->uuid.u, want) == 0) {
            if ((chr->properties & (BLE_GATT_CHR_F_NOTIFY | BLE_GATT_CHR_F_INDICATE)) && !l->notify_handle) {
                l->notify_handle = chr->val_handle;
                l->notify_end = l->svc_end;
            }
            // Selalu prioritaskan 0xFFE1 untuk write_handle (menimpa fallback 0xFFE2 bila 0xFFE2 muncul lebih dulu)
            if (chr->properties & (BLE_GATT_CHR_F_WRITE_NO_RSP | BLE_GATT_CHR_F_WRITE)) {
                l->write_handle = chr->val_handle;
            }
            if (!l->notify_handle && l->role == ROLE_FD) {
                l->notify_handle = chr->val_handle;
                l->notify_end = l->svc_end;
            }
        } else if (l->role == ROLE_JK && ble_uuid_cmp(&chr->uuid.u, &UUID_JK2.u) == 0) {
            if ((chr->properties & (BLE_GATT_CHR_F_WRITE_NO_RSP | BLE_GATT_CHR_F_WRITE)) && !l->write_handle) {
                l->write_handle = chr->val_handle;
            }
        }
        return 0;
    }
    if (err->status == BLE_HS_EDONE && l->notify_handle) {
        if (!l->write_handle) l->write_handle = l->notify_handle;
        if (l->notify_handle < l->notify_end) {
            if (ble_gattc_disc_all_dscs(ch, l->notify_handle, l->notify_end, dsc_cb, l) != 0) drop_link(ch);
            return 0;
        }
    }
    ESP_LOGW(TAG, "[GAGAL] Characteristic GATT (0x%04X) tidak ditemukan pada %s",
             l->role == ROLE_JK ? 0xFFE1 : 0xFFEC, l->role == ROLE_JK ? "JK BMS" : "Fardriver");
    if (l->role == ROLE_FD && !s_fd_mac_set) mark_not_fd(&l->peer_addr);
    drop_link(ch);
    return 0;
}

static int svc_cb(uint16_t ch, const struct ble_gatt_error *err, const struct ble_gatt_svc *svc, void *arg)
{
    Link *l = (Link *)arg;
    if (err->status == 0) { l->svc_start = svc->start_handle; l->svc_end = svc->end_handle; return 0; }
    if (err->status == BLE_HS_EDONE && l->svc_end) {
        if (ble_gattc_disc_all_chrs(ch, l->svc_start, l->svc_end, chr_cb, l) != 0) drop_link(ch);
        return 0;
    }
    ESP_LOGW(TAG, "[GAGAL] Service GATT 0xFFE0 tidak ditemukan pada %s",
             l->role == ROLE_JK ? "JK BMS" : "Fardriver");
    if (l->role == ROLE_FD && !s_fd_mac_set) mark_not_fd(&l->peer_addr);
    drop_link(ch);
    return 0;
}

static int mtu_cb(uint16_t ch, const struct ble_gatt_error *, uint16_t, void *arg)
{
    Link *l = (Link *)arg;
    if (ble_gattc_disc_svc_by_uuid(ch, &UUID_SVC.u, svc_cb, l) != 0) drop_link(ch);
    return 0;
}

// ============================================================================
//  Scan, klasifikasi, connect
// ============================================================================
static Cand *cand_get(const ble_addr_t *a)
{
    Cand *free_slot = nullptr;
    for (auto &c : cands) {
        if (c.used && c.addr.type == a->type && memcmp(c.addr.val, a->val, 6) == 0) return &c;
        if (!c.used && !free_slot) free_slot = &c;
    }
    if (!free_slot) { free_slot = &cands[0]; }          // tabel penuh -> timpa slot pertama
    memset(free_slot, 0, sizeof(Cand));
    free_slot->used = true;
    free_slot->addr = *a;
    return free_slot;
}

static bool parse_mac(const char *str, uint8_t out[6])
{
    unsigned b[6];
    if (strlen(str) != 17 || sscanf(str, "%x:%x:%x:%x:%x:%x", &b[0], &b[1], &b[2], &b[3], &b[4], &b[5]) != 6)
        return false;
    for (int i = 0; i < 6; i++) out[i] = (uint8_t)b[i];
    return true;
}

static bool mac_matches(const ble_addr_t *a, const uint8_t mac[6])
{
    for (int i = 0; i < 6; i++) if (a->val[5 - i] != mac[i]) return false;
    return true;
}

static void mark_not_fd(const ble_addr_t *a)
{
    for (auto &c : cands) {
        if (c.used && c.addr.type == a->type && memcmp(c.addr.val, a->val, 6) == 0) {
            c.not_fd = true;
            return;
        }
    }
}

static void mark_cand_cooldown(const ble_addr_t *a, uint32_t ms)
{
    for (auto &c : cands) {
        if (c.used && c.addr.type == a->type && memcmp(c.addr.val, a->val, 6) == 0) {
            c.cooldown_until = now_ms() + ms;
            return;
        }
    }
}

static void connect_to(int role, const ble_addr_t *addr, const char *name)
{
    char mac_str[18];
    fmt_mac(addr, mac_str);
    ble_gap_disc_cancel();
    s_scanning = false;
    links[role].peer_addr = *addr;
    ESP_LOGI(TAG, "Mencoba menghubungkan ke %s [%s] %s...",
             role == ROLE_JK ? "JK BMS" : "Fardriver", mac_str, name && name[0] ? name : "");
    struct ble_gap_conn_params cp = {};
    cp.scan_itvl = 0x0060;
    cp.scan_window = 0x0030;
    cp.itvl_min = 32;                    // 40 ms (aman untuk koeksistensi WiFi + 2 BLE)
    cp.itvl_max = 64;                    // 80 ms
    cp.latency = 0;
    cp.supervision_timeout = 600;        // 6.0 detik (tahan lonjakan trafik WiFi MQTTS)
    cp.min_ce_len = 0;
    cp.max_ce_len = 0;
    int rc = ble_gap_connect(s_own_addr_type, addr, 10000, &cp, gap_event, &links[role]);
    if (rc == 0) {
        s_connecting = true;
        s_conn_role = role;
        s_conn_t0 = now_ms();
    } else {
        ESP_LOGW(TAG, "[GAGAL] ble_gap_connect ke %s [%s] gagal rc=%d",
                 role == ROLE_JK ? "JK BMS" : "Fardriver", mac_str, rc);
    }
}

static void on_disc(const struct ble_gap_event *ev)
{
    if (!s_enabled) return;
    struct ble_hs_adv_fields f;
    if (ble_hs_adv_parse_fields(&f, ev->disc.data, ev->disc.length_data) != 0) return;
    Cand *c = cand_get(&ev->disc.addr);
    c->n++;
    if (ev->disc.event_type == BLE_HCI_ADV_RPT_EVTYPE_SCAN_RSP) c->scan_rsp = true;

    if (f.name && f.name_len) {
        c->named = true;
        size_t copy_len = f.name_len < sizeof(c->name) - 1 ? f.name_len : sizeof(c->name) - 1;
        memcpy(c->name, f.name, copy_len);
        c->name[copy_len] = '\0';
        if (!s_jk_mac_set && f.name_len >= strlen(JK_NAME_PREFIX) &&
            strncmp((const char *)f.name, JK_NAME_PREFIX, strlen(JK_NAME_PREFIX)) == 0)
            c->jk = true;
    }
    if (s_jk_mac_set && mac_matches(&ev->disc.addr, s_jk_mac)) c->jk = true;
    if (s_fd_mac_set && mac_matches(&ev->disc.addr, s_fd_mac)) c->fd_mac = true;
    for (int i = 0; i < f.num_uuids16; i++)
        if (f.uuids16[i].value == 0xFFE0) c->ffe0 = true;

    if (!c->logged && (c->jk || c->fd_mac || c->ffe0) && (c->named || c->scan_rsp || c->n >= 2)) {
        char mac_str[18];
        fmt_mac(&c->addr, mac_str);
        c->logged = true;
        ESP_LOGI(TAG, "Scan menemukan BLE [%s] nama='%s' RSSI=%d dBm%s",
                 mac_str, c->name[0] ? c->name : "-", ev->disc.rssi,
                 c->jk ? " -> cocok JK BMS!" : (c->ffe0 ? " (service 0xFFE0)" : ""));
    }

    uint32_t now = now_ms();
    if (c->cooldown_until != 0 && (int32_t)(now - c->cooldown_until) < 0) return;

    int role = -1;
    if (c->jk) {
        role = ROLE_JK;
    } else if (s_fd_mac_set) {
        if (c->fd_mac) role = ROLE_FD;
    } else if (!c->not_fd && c->ffe0 && (s_jk_mac_set || c->named || c->scan_rsp || c->n >= 8)) {
        role = ROLE_FD;                                      // iklan FFE0 selain JK BMS
    }
    if (role < 0 || s_connecting || links[role].conn != BLE_HS_CONN_HANDLE_NONE) return;
    connect_to(role, &ev->disc.addr, c->name);
}

static int gap_event(struct ble_gap_event *ev, void *arg)
{
    Link *l = (Link *)arg;
    switch (ev->type) {
    case BLE_GAP_EVENT_DISC:
        on_disc(ev);
        break;
    case BLE_GAP_EVENT_DISC_COMPLETE:
        s_scanning = false;
        break;
    case BLE_GAP_EVENT_CONNECT:
        s_connecting = false;
        s_conn_role = -1;
        if (l && ev->connect.status == 0) {
            char mac_str[18];
            fmt_mac(&l->peer_addr, mac_str);
            l->conn = ev->connect.conn_handle;
            ESP_LOGI(TAG, "[BERHASIL] Terhubung ke %s [%s], inisialisasi GATT...",
                     l->role == ROLE_JK ? "JK BMS" : "Fardriver", mac_str);
            if (ble_gattc_exchange_mtu(l->conn, mtu_cb, l) != 0) {
                if (ble_gattc_disc_svc_by_uuid(l->conn, &UUID_SVC.u, svc_cb, l) != 0) drop_link(l->conn);
            }
        } else if (l) {
            char mac_str[18];
            fmt_mac(&l->peer_addr, mac_str);
            ESP_LOGW(TAG, "[GAGAL] Koneksi ke %s [%s] gagal (status=%d)",
                     l->role == ROLE_JK ? "JK BMS" : "Fardriver", mac_str, ev->connect.status);
            mark_cand_cooldown(&l->peer_addr, l->role == ROLE_JK ? 2000 : 15000);
            reset_link(*l, l->role);
        }
        break;
    case BLE_GAP_EVENT_DISCONNECT:
        if (l) {
            char mac_str[18];
            fmt_mac(&l->peer_addr, mac_str);
            ESP_LOGW(TAG, "[TERPUTUS] Koneksi %s [%s] terputus (reason=%d)",
                     l->role == ROLE_JK ? "JK BMS" : "Fardriver", mac_str, ev->disconnect.reason);
            mark_cand_cooldown(&l->peer_addr, l->role == ROLE_JK ? 1000 : 10000);
            reset_link(*l, l->role);
        }
        break;
    case BLE_GAP_EVENT_NOTIFY_RX: {
        if (!l || !l->ready) break;
        uint8_t tmp[300];
        uint16_t n = OS_MBUF_PKTLEN(ev->notify_rx.om);
        if (n > sizeof(tmp)) break;
        if (os_mbuf_copydata(ev->notify_rx.om, 0, n, tmp) != 0) break;
        l->last_rx = now_ms();
        l->retried_init = false;
        if (l->role == ROLE_JK) jk_on_notify(l, tmp, n);
        else                    fd_on_notify(tmp, n);
        break;
    }
    default: break;
    }
    return 0;
}

static void start_scan(bool background_mode)
{
    struct ble_gap_disc_params p = {};
    // Jika salah satu perangkat BLE sudah terhubung, gunakan scan singkat & ringan (2.5 detik, duty ~10%)
    // agar antena 2.4 GHz fokus melayani WiFi MQTTS + aliran data BLE yang sudah aktif.
    p.itvl = background_mode ? 0x140 : 0x100;
    p.window = background_mode ? 0x20 : 0x30;
    p.passive = 0;
    p.filter_duplicates = 0;
    int32_t dur_ms = background_mode ? 2500 : BLE_HS_FOREVER;
    int rc = ble_gap_disc(s_own_addr_type, dur_ms, &p, gap_event, nullptr);
    if (rc == 0) s_scanning = true;
    else ESP_LOGW(TAG, "ble_gap_disc gagal rc=%d", rc);
}

// ============================================================================
//  NimBLE host & API publik
// ============================================================================
static void on_sync()
{
    ble_hs_util_ensure_addr(0);
    ble_hs_id_infer_auto(0, &s_own_addr_type);
    s_synced = true;
    ESP_LOGI(TAG, "NimBLE sync OK");
}
static void on_reset(int reason)
{
    s_synced = false;
    s_scanning = false;
    s_connecting = false;
    reset_link(links[ROLE_JK], ROLE_JK);
    reset_link(links[ROLE_FD], ROLE_FD);
    ESP_LOGW(TAG, "NimBLE reset: %d", reason);
}
static void host_task(void *) { nimble_port_run(); nimble_port_freertos_deinit(); }

// Dijalankan di dalam NimBLE host_task agar seluruh state BLE bebas race condition
static void poll_on_host(struct ble_npl_event *)
{
    if (!s_synced) return;

    if (!s_enabled) {                                   // saklar OPEN: lepas semua koneksi BLE
        if (s_scanning) { ble_gap_disc_cancel(); s_scanning = false; }
        if (s_connecting) { ble_gap_conn_cancel(); s_connecting = false; }
        for (auto &l : links)
            if (l.conn != BLE_HS_CONN_HANDLE_NONE && !l.terminating) {
                l.terminating = true;
                ble_gap_terminate(l.conn, BLE_ERR_REM_USER_CONN_TERM);
            }
        return;
    }

    uint32_t now = now_ms();
    if (s_connecting && (now - s_conn_t0 > 12000)) {
        ESP_LOGW(TAG, "[TIMEOUT] Koneksi BLE melebihi 12 detik, membatalkan percobaan...");
        ble_gap_conn_cancel();
        s_connecting = false;
        s_conn_role = -1;
    }

    Link &jk = links[ROLE_JK];
    if (jk.ready && now - jk.last_poll >= JK_POLL_MS) {
        jk.last_poll = now;
        ble_gattc_write_no_rsp_flat(jk.conn, jk.write_handle, JK_CMD_POLL, sizeof(JK_CMD_POLL));
    }

    // Watchdog anti-macet: jika BLE masih berstatus terhubung tetapi tidak ada paket data masuk
    if (jk.ready && !jk.terminating) {
        uint32_t idle = now - jk.last_rx;
        if (idle > 8000 && !jk.retried_init) {
            jk.retried_init = true;
            ESP_LOGW(TAG, "[WATCHDOG] JK BMS diam >8 dtk, mengirim ulang perintah init+poll...");
            ble_gattc_write_no_rsp_flat(jk.conn, jk.write_handle, JK_CMD_INIT, sizeof(JK_CMD_INIT));
        } else if (idle > 18000) {
            ESP_LOGW(TAG, "[WATCHDOG] JK BMS tidak mengirim data >18 dtk, memutus untuk reconnect...");
            jk.terminating = true;
            drop_link(jk.conn);
        }
    }
    Link &fd_l = links[ROLE_FD];
    if (fd_l.ready && !fd_l.terminating && (now - fd_l.last_rx > 18000)) {
        ESP_LOGW(TAG, "[WATCHDOG] Fardriver tidak mengirim data >18 dtk, memutus untuk reconnect...");
        fd_l.terminating = true;
        drop_link(fd_l.conn);
    }

    bool jk_missing = (jk.conn == BLE_HS_CONN_HANDLE_NONE);
    bool fd_missing = (fd_l.conn == BLE_HS_CONN_HANDLE_NONE);
    bool need_scan = jk_missing || fd_missing;
    bool one_connected = (!jk_missing || !fd_missing);

    if (need_scan && !s_scanning && !s_connecting) {
        if (!one_connected) {
            start_scan(false);
        } else if (s_last_bg_scan == 0 || now - s_last_bg_scan >= 8000) {
            s_last_bg_scan = now;
            start_scan(true);
        }
    } else if (!need_scan && s_scanning) {
        ble_gap_disc_cancel();
        s_scanning = false;
    }

    // Laporan status periodik setiap 3 detik di Serial Monitor
    if (now - s_last_report >= 3000) {
        s_last_report = now;
        const char *target = s_jk_mac_set ? JK_BMS_MAC : "nama prefix 'JK'";
        if (jk.conn == BLE_HS_CONN_HANDLE_NONE) {
            if (s_connecting && s_conn_role == ROLE_JK) {
                ESP_LOGI(TAG, "[STATUS JK BMS] Sedang menghubungkan ke %s...", target);
            } else {
                ESP_LOGW(TAG, "[STATUS JK BMS] BELUM TERHUBUNG — mencari %s (pastikan BMS menyala & sudah disconnect dari HP)", target);
            }
        } else if (!jk.ready) {
            ESP_LOGI(TAG, "[STATUS JK BMS] TERHUBUNG BLE — sedang mengaktifkan GATT notify...");
        } else {
            SharedData d;
            data_snapshot(&d);
            if (d.t_jk != 0 && (now - d.t_jk) < FRESH_TIMEOUT_MS) {
                ESP_LOGI(TAG, "[STATUS JK BMS] TERHUBUNG & DATA OK | V=%.2fV | I=%.2fA | SOC=%d%% (%.1f/%.1fAh) | Bal=%.3fA | Chg=%s Dsg=%s Bal=%s | %u Sel (%u..%u mV, dV=%u mV)",
                         d.bms_volt, d.bms_cur, d.bms_soc, d.bms_rem_ah, d.bms_cap_ah, d.bms_bal_cur,
                         d.bms_chg_on ? "ON" : "OFF", d.bms_dsg_on ? "ON" : "OFF", d.bms_bal_on ? "ON" : "OFF",
                         d.cell_count, d.cell_min, d.cell_max, d.cell_delta);
            } else {
                ESP_LOGW(TAG, "[STATUS JK BMS] TERHUBUNG BLE (notify aktif), menunggu balasan frame data dari BMS...");
            }
        }

        Link &fd = links[ROLE_FD];
        const char *fd_target = s_fd_mac_set ? FD_CTRL_MAC : "auto-detect 0xFFE0";
        if (fd.conn == BLE_HS_CONN_HANDLE_NONE) {
            if (s_connecting && s_conn_role == ROLE_FD) {
                ESP_LOGI(TAG, "[STATUS FARDRIVER] Sedang menghubungkan ke %s...", fd_target);
            } else {
                ESP_LOGW(TAG, "[STATUS FARDRIVER] BELUM TERHUBUNG — mencari %s (pastikan controller nyala & disconnect dari HP)", fd_target);
            }
        } else if (!fd.ready) {
            ESP_LOGI(TAG, "[STATUS FARDRIVER] TERHUBUNG BLE — sedang mengaktifkan GATT notify...");
        } else {
            SharedData d;
            data_snapshot(&d);
            if (d.t_fd != 0 && (now - d.t_fd) < FRESH_TIMEOUT_MS) {
                ESP_LOGI(TAG, "[STATUS FARDRIVER] TERHUBUNG & DATA OK | V=%.1fV | I=%.1fA | Pwr=%.0fW | RPM=%d | Spd=%.1f km/h | Gear=%d%s%s | Tc=%dC Tm=%dC",
                         d.fd_volt, d.fd_cur, d.fd_power, d.fd_rpm, d.fd_speed,
                         d.gear, d.is_reverse ? " (R)" : "", d.is_parking ? " (P)" : "",
                         d.ctrl_temp, d.mot_temp);
            } else {
                ESP_LOGW(TAG, "[STATUS FARDRIVER] TERHUBUNG BLE (notify aktif), menunggu paket data Fardriver...");
            }
        }
    }
}

void ble_manager_init(void)
{
    reset_link(links[ROLE_JK], ROLE_JK);
    reset_link(links[ROLE_FD], ROLE_FD);

    s_jk_mac_set = parse_mac(JK_BMS_MAC, s_jk_mac);
    s_fd_mac_set = parse_mac(FD_CTRL_MAC, s_fd_mac);
    ESP_LOGI(TAG, "Target JK BMS: %s | Target Fardriver: %s",
             s_jk_mac_set ? JK_BMS_MAC : "auto-detect nama 'JK*'",
             s_fd_mac_set ? FD_CTRL_MAC : "auto-detect service 0xFFE0");

    ESP_ERROR_CHECK(nimble_port_init());
    esp_log_level_set("NimBLE", ESP_LOG_WARN);
    ble_npl_event_init(&s_poll_ev, poll_on_host, nullptr);
    ble_hs_cfg.sync_cb = on_sync;
    ble_hs_cfg.reset_cb = on_reset;
    nimble_port_freertos_init(host_task);
}

void ble_manager_set_enabled(bool enabled) { s_enabled = enabled; }

void ble_manager_poll(void)
{
    if (!s_synced) return;
    if (!ble_npl_event_is_queued(&s_poll_ev))
        ble_npl_eventq_put(nimble_port_get_dflt_eventq(), &s_poll_ev);
}
