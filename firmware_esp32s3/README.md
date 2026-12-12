# Firmware ESP32-S3 (ESP-IDF v6.0.1)

Akuisisi data JK BMS + Fardriver (BLE), ADS1115, DS18B20, CAN RX, lalu kirim ke EMQX Cloud (MQTTS).

## Build
```bash
. $IDF_PATH/export.sh            # ESP-IDF v6.0.1
cd firmware_esp32s3
# edit main/app_config.h: WIFI_SSID, WIFI_PASS, MQTT_URI, MQTT_USER, MQTT_PASS, (opsional) JK_BMS_MAC
idf.py set-target esp32s3
idf.py build flash monitor
```
Komponen `espressif/onewire_bus`, `espressif/ds18b20`, dan `espressif/mqtt` diunduh otomatis dari `main/idf_component.yml`.

## Pin
| GPIO | Fungsi |
|---|---|
| 4 | Saklar BLE (LOW = aktif, OPEN = BLE putus untuk tuning via HP) |
| 5 / 6 | CAN TX / RX (SN65HVD230, 500 kbps) |
| 9 / 10 | I2C SDA / SCL (ADS1115 0x48, hanya A0) |
| 11 | DS18B20 (1-Wire) |

## Catatan
- TWAI memakai driver baru `esp_twai.h` dari komponen `esp_driver_twai` di ESP-IDF v6.0.
- Kalibrasi ADS1115 (`ADS_GAIN`, `ADS_OFFSET`) diambil dari sketch lama. Sesuaikan dengan voltage divider Anda.
- Frame CAN eksternal: `0x400` = kecepatan GPS (uint16, 0.1 km/h); `0x401` = lat & lon (int32 ×1e-6).
- Bit reverse (bit 4) dan parking (bit 5) pada register `0xE2` dibaca sesuai spesifikasi. Di sketch lama keduanya dinonaktifkan, jadi verifikasi dulu di kendaraan.
