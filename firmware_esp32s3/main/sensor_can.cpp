// ============================================================================
//  Sensor eksternal: GPS GY-NEO6MV2 (UART1), Gyro SEN0386 (UART2), DS18B20 (1-Wire)
// ============================================================================
#include "sensor_can.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "driver/uart.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "onewire_bus.h"
#include "ds18b20.h"

#include "app_config.h"
#include "shared_data.h"

static const char *TAG = "SENS";
static inline uint32_t now_ms() { return (uint32_t)(esp_timer_get_time() / 1000); }

// ---------------------------------------------------------------- GPS GY-NEO6MV2 (UART1)
static char     s_nmea_line[128];
static uint8_t  s_nmea_len = 0;
static bool     s_gps_ready = false;

static void gps_init()
{
    uart_config_t cfg = {};
    cfg.baud_rate = GPS_BAUD;
    cfg.data_bits = UART_DATA_8_BITS;
    cfg.parity    = UART_PARITY_DISABLE;
    cfg.stop_bits = UART_STOP_BITS_1;
    cfg.flow_ctrl = UART_HW_FLOWCTRL_DISABLE;
    cfg.source_clk = UART_SCLK_DEFAULT;

    if (uart_driver_install(UART_NUM_1, 1024, 0, 0, nullptr, 0) != ESP_OK ||
        uart_param_config(UART_NUM_1, &cfg) != ESP_OK ||
        uart_set_pin(UART_NUM_1, PIN_GPS_TX, PIN_GPS_RX, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE) != ESP_OK) {
        ESP_LOGE(TAG, "UART1 GPS gagal diinisialisasi");
        return;
    }
    s_gps_ready = true;
    ESP_LOGI(TAG, "GPS GY-NEO6MV2 siap (UART1 RX=GPIO%d TX=GPIO%d, %d bps)", PIN_GPS_RX, PIN_GPS_TX, GPS_BAUD);
}

static bool nmea_verify_checksum(const char *line)
{
    if (line[0] != '$') return false;
    const char *star = strchr(line, '*');
    if (!star || star[1] == '\0' || star[2] == '\0') return false;
    uint8_t calc = 0;
    for (const char *p = line + 1; p < star; p++) calc ^= (uint8_t)(*p);
    char hex[3] = { star[1], star[2], '\0' };
    uint8_t expected = (uint8_t)strtoul(hex, nullptr, 16);
    return calc == expected;
}

static float nmea_to_deg(const char *s, const char *hemi)
{
    if (!s || !s[0]) return 0.0f;
    double raw = strtod(s, nullptr);
    int deg = (int)(raw / 100.0);
    double mins = raw - deg * 100.0;
    double val = deg + mins / 60.0;
    if (hemi && (hemi[0] == 'S' || hemi[0] == 'W')) val = -val;
    return (float)val;
}

static void gps_parse_line(char *line, uint32_t now)
{
    if (!nmea_verify_checksum(line)) return;
    char *star = strchr(line, '*');
    if (star) *star = '\0';

    char *f[20];
    int nf = 0;
    char *p = line;
    while (nf < 20) {
        f[nf++] = p;
        char *comma = strchr(p, ',');
        if (!comma) break;
        *comma = '\0';
        p = comma + 1;
    }
    if (nf < 7) return;

    size_t tlen = strlen(f[0]);
    bool is_rmc = (tlen >= 4 && strcmp(f[0] + tlen - 3, "RMC") == 0);
    bool is_gga = (tlen >= 4 && strcmp(f[0] + tlen - 3, "GGA") == 0);

    if (is_rmc && nf >= 8) {
        bool valid = (f[2][0] == 'A');
        portENTER_CRITICAL(&g_mux);
        g_data.gps_fix = valid;
        if (valid) {
            if (f[3][0] && f[5][0]) {
                g_data.gps_lat = nmea_to_deg(f[3], f[4]);
                g_data.gps_lon = nmea_to_deg(f[5], f[6]);
            }
            if (f[7][0]) g_data.gps_spd = strtof(f[7], nullptr) * 1.852f;  // knot -> km/h
        }
        g_data.t_gps = now;
        portEXIT_CRITICAL(&g_mux);
    } else if (is_gga && nf >= 10) {
        int fix_q = atoi(f[6]);
        uint8_t sats = (uint8_t)atoi(f[7]);
        portENTER_CRITICAL(&g_mux);
        g_data.gps_sats = sats;
        g_data.gps_fix = (fix_q > 0);
        if (fix_q > 0) {
            if (f[2][0] && f[4][0]) {
                g_data.gps_lat = nmea_to_deg(f[2], f[3]);
                g_data.gps_lon = nmea_to_deg(f[4], f[5]);
            }
            if (f[9][0]) g_data.gps_alt = strtof(f[9], nullptr);
        }
        g_data.t_gps = now;
        portEXIT_CRITICAL(&g_mux);
    }
}

static void gps_poll(uint32_t now)
{
    if (!s_gps_ready) return;
    uint8_t rx[128];
    int n = uart_read_bytes(UART_NUM_1, rx, sizeof(rx), 0);
    for (int i = 0; i < n; i++) {
        char c = (char)rx[i];
        if (c == '$') {
            s_nmea_len = 0;
            s_nmea_line[s_nmea_len++] = c;
        } else if (s_nmea_len > 0) {
            if (c == '\r' || c == '\n') {
                s_nmea_line[s_nmea_len] = '\0';
                gps_parse_line(s_nmea_line, now);
                s_nmea_len = 0;
            } else if (s_nmea_len < sizeof(s_nmea_line) - 1) {
                s_nmea_line[s_nmea_len++] = c;
            } else {
                s_nmea_len = 0;
            }
        }
    }
}

// ---------------------------------------------------------------- Gyro / IMU SEN0386 (UART2)
static uint8_t s_gyro_buf[11];
static uint8_t s_gyro_idx = 0;
static bool    s_gyro_ready = false;

static void gyro_init()
{
    uart_config_t cfg = {};
    cfg.baud_rate = GYRO_BAUD;
    cfg.data_bits = UART_DATA_8_BITS;
    cfg.parity    = UART_PARITY_DISABLE;
    cfg.stop_bits = UART_STOP_BITS_1;
    cfg.flow_ctrl = UART_HW_FLOWCTRL_DISABLE;
    cfg.source_clk = UART_SCLK_DEFAULT;

    if (uart_driver_install(UART_NUM_2, 1024, 0, 0, nullptr, 0) != ESP_OK ||
        uart_param_config(UART_NUM_2, &cfg) != ESP_OK ||
        uart_set_pin(UART_NUM_2, PIN_GYRO_TX, PIN_GYRO_RX, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE) != ESP_OK) {
        ESP_LOGE(TAG, "UART2 Gyro SEN0386 gagal diinisialisasi");
        return;
    }

    // Perintah konfigurasi WitMotion / SEN0386: aktifkan Acc (0x51) + Gyro (0x52) + Angle (0x53)
    static const uint8_t CMD_UNLOCK[5]     = {0xFF, 0xAA, 0x69, 0x88, 0xB5};
    static const uint8_t CMD_ENABLE_ALL[5] = {0xFF, 0xAA, 0x02, 0x0E, 0x00};
    static const uint8_t CMD_SAVE[5]       = {0xFF, 0xAA, 0x00, 0x00, 0x00};

    uart_write_bytes(UART_NUM_2, CMD_UNLOCK, sizeof(CMD_UNLOCK));
    vTaskDelay(pdMS_TO_TICKS(100));
    uart_write_bytes(UART_NUM_2, CMD_ENABLE_ALL, sizeof(CMD_ENABLE_ALL));
    vTaskDelay(pdMS_TO_TICKS(100));
    uart_write_bytes(UART_NUM_2, CMD_SAVE, sizeof(CMD_SAVE));
    vTaskDelay(pdMS_TO_TICKS(100));

    s_gyro_ready = true;
    ESP_LOGI(TAG, "Gyro SEN0386 siap (UART2 RX=GPIO%d TX=GPIO%d, %d bps)", PIN_GYRO_RX, PIN_GYRO_TX, GYRO_BAUD);
}

static void gyro_parse_packet(const uint8_t *buf, uint32_t now)
{
    uint8_t sum = 0;
    for (int i = 0; i < 10; i++) sum += buf[i];
    if (sum != buf[10]) return;

    int16_t rawX = (int16_t)((buf[3] << 8) | buf[2]);
    int16_t rawY = (int16_t)((buf[5] << 8) | buf[4]);
    int16_t rawZ = (int16_t)((buf[7] << 8) | buf[6]);
    int16_t rawT = (int16_t)((buf[9] << 8) | buf[8]);

    portENTER_CRITICAL(&g_mux);
    switch (buf[1]) {
    case 0x51: // Akselerasi (m/s^2) + Suhu internal
        g_data.acc_x    = (rawX / 32768.0f) * 16.0f * 9.8f;
        g_data.acc_y    = (rawY / 32768.0f) * 16.0f * 9.8f;
        g_data.acc_z    = (rawZ / 32768.0f) * 16.0f * 9.8f;
        g_data.imu_temp = rawT / 100.0f;
        g_data.t_imu    = now;
        break;
    case 0x52: // Gyroscope (deg/s)
        g_data.gyro_x = (rawX / 32768.0f) * 2000.0f;
        g_data.gyro_y = (rawY / 32768.0f) * 2000.0f;
        g_data.gyro_z = (rawZ / 32768.0f) * 2000.0f;
        g_data.t_imu  = now;
        break;
    case 0x53: // Sudut Roll, Pitch, Yaw (deg)
        g_data.roll  = (rawX / 32768.0f) * 180.0f;
        g_data.pitch = (rawY / 32768.0f) * 180.0f;
        g_data.yaw   = (rawZ / 32768.0f) * 180.0f;
        g_data.t_imu = now;
        break;
    default:
        break;
    }
    portEXIT_CRITICAL(&g_mux);
}

static void gyro_poll(uint32_t now)
{
    if (!s_gyro_ready) return;
    uint8_t rx[128];
    int n = uart_read_bytes(UART_NUM_2, rx, sizeof(rx), 0);
    for (int i = 0; i < n; i++) {
        uint8_t b = rx[i];
        if (s_gyro_idx == 0) {
            if (b == 0x55) s_gyro_buf[s_gyro_idx++] = b;
        } else if (s_gyro_idx == 1) {
            if (b == 0x51 || b == 0x52 || b == 0x53) {
                s_gyro_buf[s_gyro_idx++] = b;
            } else if (b == 0x55) {
                s_gyro_buf[0] = 0x55;
                s_gyro_idx = 1;
            } else {
                s_gyro_idx = 0;
            }
        } else {
            s_gyro_buf[s_gyro_idx++] = b;
            if (s_gyro_idx == 11) {
                gyro_parse_packet(s_gyro_buf, now);
                s_gyro_idx = 0;
            }
        }
    }
}

// ---------------------------------------------------------------- DS18B20
static ds18b20_device_handle_t s_ds = nullptr;
static bool     s_ds_busy = false;
static uint32_t s_ds_t0   = 0;

static void ds_init()
{
    onewire_bus_handle_t bus = nullptr;
    onewire_bus_config_t bc = {};
    bc.bus_gpio_num = PIN_DS18B20;
    bc.flags.en_pull_up = true;
    onewire_bus_rmt_config_t rc = {};
    rc.max_rx_bytes = 10;
    if (onewire_new_bus_rmt(&bc, &rc, &bus) != ESP_OK) { ESP_LOGE(TAG, "1-Wire bus gagal"); return; }

    onewire_device_iter_handle_t iter = nullptr;
    onewire_device_t dev;
    if (onewire_new_device_iter(bus, &iter) != ESP_OK) return;
    while (onewire_device_iter_get_next(iter, &dev) == ESP_OK) {
        ds18b20_config_t cfg = {};
        if (ds18b20_new_device_from_enumeration(&dev, &cfg, &s_ds) == ESP_OK) { ESP_LOGI(TAG, "DS18B20 ditemukan"); break; }
    }
    onewire_del_device_iter(iter);
    if (!s_ds) ESP_LOGW(TAG, "DS18B20 tidak ditemukan");
}

static void ds_poll(uint32_t now)
{
    if (!s_ds) return;
    if (!s_ds_busy) {
        if (ds18b20_trigger_temperature_conversion(s_ds) == ESP_OK) { s_ds_busy = true; s_ds_t0 = now; }
        return;
    }
    if (now - s_ds_t0 < 800) return;                        // konversi 12-bit ~750 ms
    float t;
    if (ds18b20_get_temperature(s_ds, &t) == ESP_OK) {
        portENTER_CRITICAL(&g_mux);
        g_data.ds_temp = t;
        g_data.t_ds = now;
        portEXIT_CRITICAL(&g_mux);
    }
    s_ds_busy = false;
}

// ---------------------------------------------------------------- API
static uint32_t s_last_sens_log = 0;

void sensor_can_init(void)
{
    gps_init();
    gyro_init();
    ds_init();
}

void sensor_can_poll(void)
{
    uint32_t now = now_ms();
    gps_poll(now);
    gyro_poll(now);
    ds_poll(now);

    if (now - s_last_sens_log >= 5000) {
        s_last_sens_log = now;
        SharedData d;
        data_snapshot(&d);

        bool gps_uart_ok = (d.t_gps != 0 && (now - d.t_gps) < FRESH_TIMEOUT_MS);
        if (gps_uart_ok && d.gps_fix) {
            ESP_LOGI(TAG, "[STATUS GPS] FIX OK | Lat=%.6f Lon=%.6f | Spd=%.1f km/h | Alt=%.1f m | Sat=%u",
                     d.gps_lat, d.gps_lon, d.gps_spd, d.gps_alt, d.gps_sats);
        } else if (gps_uart_ok) {
            ESP_LOGW(TAG, "[STATUS GPS] NMEA OK, menunggu sinyal satelit (No Fix) | Sat=%u", d.gps_sats);
        } else {
            ESP_LOGW(TAG, "[STATUS GPS] Tidak ada data UART1 (cek kabel TX->GPIO%d, RX->GPIO%d)", PIN_GPS_RX, PIN_GPS_TX);
        }

        bool imu_ok = (d.t_imu != 0 && (now - d.t_imu) < FRESH_TIMEOUT_MS);
        if (imu_ok) {
            ESP_LOGI(TAG, "[STATUS GYRO] DATA OK | Roll=%.1f Pitch=%.1f Yaw=%.1f | Acc=(%.2f,%.2f,%.2f) | Gyro=(%.1f,%.1f,%.1f) | T=%.1fC",
                     d.roll, d.pitch, d.yaw, d.acc_x, d.acc_y, d.acc_z, d.gyro_x, d.gyro_y, d.gyro_z, d.imu_temp);
        } else {
            ESP_LOGW(TAG, "[STATUS GYRO] Tidak ada data UART2 (cek kabel TX->GPIO%d, RX->GPIO%d)", PIN_GYRO_RX, PIN_GYRO_TX);
        }
    }
}
