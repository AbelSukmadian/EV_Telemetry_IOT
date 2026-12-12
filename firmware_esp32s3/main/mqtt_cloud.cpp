// ============================================================================
//  WiFi STA + MQTTS ke EMQX Cloud (Core 0)
// ============================================================================
#include "mqtt_cloud.h"

#include <stdio.h>
#include <string.h>

#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mqtt_client.h"

#include "app_config.h"
#include "shared_data.h"

static const char *TAG = "CLOUD";
static esp_mqtt_client_handle_t s_client = nullptr;
static volatile bool s_wifi_ok = false;
static volatile bool s_mqtt_ok = false;
static bool s_mqtt_started = false;

static inline uint32_t now_ms() { return (uint32_t)(esp_timer_get_time() / 1000); }
static inline bool fresh(uint32_t t, uint32_t now) { return t != 0 && (now - t) < FRESH_TIMEOUT_MS; }

// ---------------------------------------------------------------- WiFi
static void wifi_event(void *, esp_event_base_t base, int32_t id, void *)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        s_wifi_ok = false;
        ESP_LOGW(TAG, "WiFi putus, mencoba lagi");
        esp_wifi_connect();
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        s_wifi_ok = true;
        ESP_LOGI(TAG, "WiFi terhubung");
        if (s_client) {
            if (!s_mqtt_started) {
                esp_mqtt_client_start(s_client);
                s_mqtt_started = true;
            } else if (!s_mqtt_ok) {
                esp_mqtt_client_reconnect(s_client);
            }
        }
    }
}

static void wifi_start()
{
    esp_netif_create_default_wifi_sta();
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event, nullptr));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_event, nullptr));

    wifi_config_t wc = {};
    strlcpy((char *)wc.sta.ssid, WIFI_SSID, sizeof(wc.sta.ssid));
    strlcpy((char *)wc.sta.password, WIFI_PASS, sizeof(wc.sta.password));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wc));
    ESP_ERROR_CHECK(esp_wifi_start());
    // WAJIB WIFI_PS_MIN_MODEM saat WiFi + BLE berjalan bersamaan di antena 2.4 GHz yang sama
    esp_wifi_set_ps(WIFI_PS_MIN_MODEM);
}

// ---------------------------------------------------------------- MQTT
static void mqtt_event(void *, esp_event_base_t, int32_t id, void *event_data)
{
    if (id == MQTT_EVENT_CONNECTED) {
        s_mqtt_ok = true;
        esp_mqtt_client_publish(s_client, TOPIC_STATUS, "online", 0, 1, 1);
        ESP_LOGI(TAG, "[BERHASIL] MQTT terhubung ke EMQX Cloud!");
    } else if (id == MQTT_EVENT_DISCONNECTED) {
        s_mqtt_ok = false;
        ESP_LOGW(TAG, "MQTT terputus");
    } else if (id == MQTT_EVENT_ERROR) {
        auto *ev = (esp_mqtt_event_handle_t)event_data;
        if (ev && ev->error_handle) {
            ESP_LOGW(TAG, "MQTT error: type=%d tls_err=0x%x sock_errno=%d",
                     ev->error_handle->error_type,
                     ev->error_handle->esp_tls_last_esp_err,
                     ev->error_handle->esp_transport_sock_errno);
        }
    }
}

static void mqtt_init()
{
    esp_mqtt_client_config_t cfg = {};
    cfg.broker.address.uri = MQTT_URI;
    // Jangan set skip_cert_common_name_check = true karena di esp-tls hal itu mematikan TLS SNI,
    // sedangkan EMQX Cloud Serverless wajib menerima SNI hostname untuk merutekan tenant broker.
    cfg.broker.verification.skip_cert_common_name_check = false;
    cfg.credentials.username = MQTT_USER;
    cfg.credentials.authentication.password = MQTT_PASS;
    cfg.session.keepalive = 30;
    cfg.session.last_will.topic = TOPIC_STATUS;               // LWT retained
    cfg.session.last_will.msg = "offline";
    cfg.session.last_will.msg_len = 7;
    cfg.session.last_will.qos = 1;
    cfg.session.last_will.retain = 1;
    cfg.network.reconnect_timeout_ms = 5000;
    cfg.network.timeout_ms = 15000;
    cfg.buffer.size = 1024;
    cfg.outbox.limit = 8192;

    s_client = esp_mqtt_client_init(&cfg);
    if (!s_client) {
        ESP_LOGE(TAG, "MQTT init gagal: pastikan MQTT_URI diawali mqtts://");
        return;
    }
    esp_mqtt_client_register_event(s_client, MQTT_EVENT_ANY, mqtt_event, nullptr);
}

// ---------------------------------------------------------------- Publisher
static void publish_telemetry()
{
    SharedData d;
    data_snapshot(&d);
    uint32_t now = now_ms();
    bool jk = fresh(d.t_jk, now), fd = fresh(d.t_fd, now);
    bool gps = fresh(d.t_gps, now);
    bool gps_fix = gps && d.gps_fix;
    bool imu = fresh(d.t_imu, now), ds = fresh(d.t_ds, now);

    char buf[896];
    int n = snprintf(buf, sizeof(buf),
        "{\"jk\":%d,\"fd\":%d,\"gps\":%d,\"gps_fix\":%d,\"imu\":%d,\"ds\":%d,\"ble\":%d,"
        "\"v\":%.1f,\"a\":%.1f,\"pwr\":%.0f,\"spd\":%.1f,\"rpm\":%d,\"tc\":%d,\"tm\":%d,\"soc\":%d,"
        "\"gear\":%d,\"rev\":%d,\"park\":%d,"
        "\"bms_v\":%.2f,\"bms_a\":%.2f,\"bms_soc\":%d,\"bms_rem\":%.1f,\"bms_cap\":%.1f,\"bms_bal_a\":%.3f,"
        "\"bms_chg\":%d,\"bms_dsg\":%d,\"bms_bal\":%d,"
        "\"bms_tm\":%.1f,\"bms_t1\":%.1f,\"bms_t2\":%.1f,"
        "\"cmin\":%u,\"cmax\":%u,\"cdelta\":%u,"
        "\"ds_t\":%.2f,"
        "\"gps_spd\":%.1f,\"lat\":%.6f,\"lon\":%.6f,\"gps_alt\":%.1f,\"gps_sats\":%u,"
        "\"roll\":%.1f,\"pitch\":%.1f,\"yaw\":%.1f,"
        "\"ax\":%.2f,\"ay\":%.2f,\"az\":%.2f,"
        "\"gx\":%.1f,\"gy\":%.1f,\"gz\":%.1f,\"imu_t\":%.1f}",
        jk, fd, gps, gps_fix, imu, ds, d.ble_sw_on,
        d.fd_volt, d.fd_cur, d.fd_power, d.fd_speed, d.fd_rpm, d.ctrl_temp, d.mot_temp, d.fd_soc,
        d.gear, d.is_reverse, d.is_parking,
        d.bms_volt, d.bms_cur, d.bms_soc, d.bms_rem_ah, d.bms_cap_ah, d.bms_bal_cur,
        d.bms_chg_on, d.bms_dsg_on, d.bms_bal_on,
        d.bms_t_mosfet, d.bms_t1, d.bms_t2,
        d.cell_min, d.cell_max, d.cell_delta,
        d.ds_temp,
        d.gps_spd, d.gps_lat, d.gps_lon, d.gps_alt, d.gps_sats,
        d.roll, d.pitch, d.yaw,
        d.acc_x, d.acc_y, d.acc_z,
        d.gyro_x, d.gyro_y, d.gyro_z, d.imu_temp);
    if (n > 0 && n < (int)sizeof(buf)) esp_mqtt_client_publish(s_client, TOPIC_TELEMETRY, buf, n, 0, 0);
}

static void publish_cells()
{
    SharedData d;
    data_snapshot(&d);
    if (!fresh(d.t_jk, now_ms()) || d.cell_count == 0) return;

    char buf[256];
    int n = snprintf(buf, sizeof(buf), "{\"cells\":[");
    for (int i = 0; i < d.cell_count && i < 24; i++)
        n += snprintf(buf + n, sizeof(buf) - n, "%u%s", d.cells[i], (i == d.cell_count - 1) ? "" : ",");
    n += snprintf(buf + n, sizeof(buf) - n, "]}");
    esp_mqtt_client_publish(s_client, TOPIC_CELLS, buf, n, 0, 0);
}

static void cloud_task(void *)
{
    mqtt_init();
    wifi_start();
    uint32_t last_tel = 0, last_cells = 0, last_stat = 0;
    for (;;) {
        uint32_t now = now_ms();
        if (s_mqtt_ok) {
            if (now - last_tel >= PUBLISH_TEL_MS)     { last_tel = now;   publish_telemetry(); }
            if (now - last_cells >= PUBLISH_CELLS_MS) { last_cells = now; publish_cells(); }
        }
        if (now - last_stat >= 5000) {
            last_stat = now;
            ESP_LOGI(TAG, "[STATUS CLOUD] WiFi=%s | MQTT=%s",
                     s_wifi_ok ? "TERHUBUNG" : "MENUNGGU",
                     s_mqtt_ok ? "ONLINE (mengirim ke dashboard)" : "OFFLINE (menghubungkan...)");
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

void mqtt_cloud_start(void)
{
    xTaskCreatePinnedToCore(cloud_task, "cloud", 8192, nullptr, 3, nullptr, 0);   // Core 0
}
