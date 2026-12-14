#pragma once
// ============================================================================
//  Konfigurasi aplikasi: pin, WiFi, MQTT, interval, kalibrasi
// ============================================================================
#include "driver/gpio.h"

// ---------- Pin hardware ----------
#define USE_BLE_SWITCH 0 // 0 = BLE selalu ON, 1 = aktifkan saklar fisik GPIO 12
#define PIN_BLE_SW                                                             \
  GPIO_NUM_12 // Saklar BLE (INPUT_PULLUP): LOW = BLE aktif, HIGH = BLE putus
#define PIN_GYRO_RX GPIO_NUM_5 // SEN0386 TX -> ESP32-S3 RX (UART2, 115200 bps)
#define PIN_GYRO_TX GPIO_NUM_4 // SEN0386 RX -> ESP32-S3 TX (UART2, 115200 bps)
#define PIN_GPS_RX GPIO_NUM_7  // GY-NEO6MV2 TX -> ESP32-S3 RX (UART1, 9600 bps)
#define PIN_GPS_TX GPIO_NUM_6
  // GY-NEO6MV2 RX -> ESP32-S3 TX (UART1, 9600 bps)
#define PIN_DS18B20 GPIO_NUM_15 // 1-Wire (RMT)

#define GPS_BAUD 9600
#define GYRO_BAUD 115200

// ---------- WiFi & MQTT (EMQX Cloud) ----------
#define WIFI_SSID "ITS-WIFI4"
#define WIFI_PASS "itssurabaya"

#define MQTT_URI "mqtts://zaec7100.ala.asia-southeast1.emqxsl.com:8883"
#define MQTT_USER "esp32-device"
#define MQTT_PASS "12345678"

#define TOPIC_TELEMETRY "fardriver/telemetry"
#define TOPIC_CELLS "fardriver/cells"
#define TOPIC_STATUS "fardriver/status"

#define PUBLISH_TEL_MS 200
#define PUBLISH_CELLS_MS 3000

// ---------- JK BMS ----------
#define JK_BMS_MAC                                                             \
  "C8:47:8C:E8:D7:41" // contoh "C8:47:80:12:34:56"; kosong = deteksi lewat nama
#define JK_NAME_PREFIX "JK"
#define JK_POLL_MS 1000

// ---------- Fardriver ----------
#define FD_CTRL_MAC                                                            \
  "" // dikosongkan karena MAC Fardriver berubah tiap boot; auto-detect via
     // service 0xFFE0 & char 0xFFEC
#define FD_MOTOR_POLE_PAIRS 20
#define FD_WHEEL_CIRC_M 1.416f

// ---------- Timeout "data masih segar" ----------
#define FRESH_TIMEOUT_MS 6000
