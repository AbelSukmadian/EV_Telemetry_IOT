# Sistem Telemetri & Analitik IoT Kendaraan Listrik (ESP32-S3 + Cloud)

```
JK BMS (BLE) ─┐
Fardriver (BLE)├─> ESP32-S3 ──MQTTS 8883──> EMQX Cloud ──> cloud_backend (worker -> TimescaleDB -> REST API)
ADS1115 / DS18B20 / CAN RX ─┘                     └──WSS 8084──> web_dashboard (live) + REST API (historis)
```

| Folder | Isi |
|---|---|
| `firmware_esp32s3/` | Firmware ESP-IDF v6.0.1 (C++): dual BLE NimBLE, ADS1115, DS18B20, CAN RX, MQTTS |
| `cloud_backend/` | FastAPI + aiomqtt + asyncpg + TimescaleDB (Docker Compose) |
| `web_dashboard/` | Dashboard HTML/CSS/JS (Chart.js + MQTT.js): live dan historis |

Topik MQTT: `fardriver/telemetry` (500 ms), `fardriver/cells` (3 detik), `fardriver/status` (LWT `online`/`offline`, retained).

## 1. Firmware
```bash
. $IDF_PATH/export.sh                 # ESP-IDF v6.0.1
cd firmware_esp32s3
# edit main/app_config.h: WIFI_SSID, WIFI_PASS, MQTT_URI, MQTT_USER, MQTT_PASS
idf.py set-target esp32s3
idf.py build flash monitor
```
Detail pin dan catatan ada di `firmware_esp32s3/README.md`.

## 2. Backend & database
```bash
cd cloud_backend
cp .env.example .env                  # isi password DB dan kredensial MQTT (host, user, password)
docker compose up -d
docker compose logs -f backend        # cek "MQTT terhubung"
```
API tersedia di `http://localhost:8000` (dokumentasi interaktif di `/docs`):

| Endpoint | Fungsi |
|---|---|
| `GET /api/trips` | Daftar sesi: durasi, jarak, energi (Wh), Wh/km, regen (Wh), ΔV sel maks |
| `GET /api/telemetry/history?start=&end=` atau `?trip_id=` | Deret waktu historis (otomatis di-downsample) |
| `GET /api/analytics/summary?trip_id=` | Efisiensi, korelasi DS18B20 vs suhu motor/controller/BMS, cell imbalance |
| `GET /api/export/csv?start=&end=` atau `?trip_id=` | Ekspor CSV |

Definisi: `energy_wh` = integral daya positif, `regen_wh` = integral daya negatif, `wh_per_km` = (energy − regen) / jarak. Trip dimulai saat arus motor ≥ `TRIP_ACTIVE_CUR_A` atau kendaraan bergerak, dan berakhir setelah `TRIP_IDLE_TIMEOUT_S` tanpa aktivitas atau saat ESP32 offline.

## 3. Dashboard
- **Lewat backend (paling mudah):** buka `http://localhost:8000/`. Folder `web_dashboard` otomatis dilayani Docker Compose.
- **Atau** buka `web_dashboard/index.html` langsung di browser, lalu isi "URL backend API" di tab Analitik.
- Tab **Live Telemetry**: isi host EMQX, port `8084`, serta user dan password yang punya izin *subscribe* saja.
- Tab **Analitik & Riwayat**: pilih sesi lalu *Tampilkan*, dan *Unduh CSV* untuk ekspor.

Catatan keamanan: gunakan user MQTT terpisah untuk ESP32 (publish), backend (subscribe) dan dashboard (subscribe-only). Kredensial di `app_config.h` dan `.env` jangan di-commit.
