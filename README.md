# EV Telemetry IoT — Sistem Telemetri, Monitoring & Analitik Kendaraan Listrik

Sistem telemetri kendaraan listrik berbasis **ESP32-S3 (ESP-IDF v6.0.1)**, **EMQX Cloud Serverless**, **Supabase PostgreSQL**, dan **Web Dashboard (Netlify)** yang memantau kondisi **JK BMS**, **Controller Fardriver**, **GPS (GY-NEO6MV2)**, **Gyro/IMU 9-Axis (SEN0386)**, dan **Sensor Suhu DS18B20** secara *realtime* (5 Hz) serta menyimpan riwayat data secara otomatis ke cloud **tanpa server backend tambahan**.

Project ini juga dilengkapi **skema simulator dummy 2 mikrokontroler (ESP32-S3 + ESP32-C3 Mini)** untuk pengujian laboratorium tanpa harus menyalakan kendaraan listrik asli.

---

## 1. Latar Belakang

Kendaraan listrik (*Electric Vehicle / EV*) membutuhkan pemantauan parameter kelistrikan, termal, dinamika gerak, dan kesehatan baterai secara berkelanjutan. Pada umumnya, pengguna motor listrik hanya dapat memantau **JK BMS** dan **Controller Fardriver** secara terpisah melalui aplikasi ponsel Bluetooth dalam jarak dekat, tanpa pencatatan riwayat (*data logging*), tanpa integrasi sensor eksternal (GPS, IMU, suhu lingkungan/komponen), dan tanpa analitik efisiensi energi.

Di sisi lain, membangun sistem IoT kendaraan listrik yang *full online* sering terkendala biaya sewa server backend 24/7 atau masalah *cold start/sleep* pada layanan hosting gratis. Oleh karena itu, dirancang sistem telemetri terpadu berbasis **ESP32-S3 Dual-BLE + MQTTS** yang memanfaatkan arsitektur **0-Server Backend (EMQX Cloud Webhook → Supabase PostgreSQL + Netlify Static Dashboard)** agar seluruh data dapat dipantau secara *realtime* dari mana saja dan tersimpan permanen di database cloud.

---

## 2. Tujuan

1. **Mengintegrasikan seluruh sumber data EV dalam satu node ESP32-S3:** menggabungkan akuisisi nirkabel Dual-BLE (**JK BMS** & **Fardriver**) dengan sensor kabel (**GPS GY-NEO6MV2**, **Gyro/IMU SEN0386**, dan **DS18B20**).
2. **Menyediakan monitoring *realtime* berlatensi rendah (5 Hz / 200 ms)** melalui protokol **MQTTS (TLS 8883)** dan **WebSocket Secure (WSS 8084)** ke Web Dashboard responsif.
3. **Menyimpan data historis otomatis ke database cloud (Supabase PostgreSQL)** langsung melalui **EMQX Cloud Data Integration (HTTP Webhook)** tanpa memerlukan komputer lokal atau server backend berbayar.
4. **Menyediakan analitik performa & ekspor data (CSV):** meliputi perhitungan konsumsi energi (Wh), efisiensi (Wh/km), energi regeneratif (Wh), *cell imbalance* ($\Delta V$ sel baterai), serta korelasi suhu.
5. **Menyediakan lingkungan pengujian mandiri (*hardware-in-the-loop dummy*)** menggunakan **ESP32-S3** (Dummy JK BMS) dan **ESP32-C3 Mini** (Dummy Fardriver) untuk simulasi siklus berkendara tanpa mengubah firmware utama.

---

## 3. Arsitektur Sistem

### Arsitektur Utama (Full Cloud — 0 Server Backend)

```text
  [JK BMS (BLE 0xFFE1)] ───────┐
  [Fardriver (BLE 0xFFEC)] ────┤
  [GPS GY-NEO6MV2 (UART1)] ────┼──► [ESP32-S3 Telemetry]
  [Gyro SEN0386 (UART2)] ──────┤     (ESP-IDF v6.0.1,
  [DS18B20 (1-Wire RMT)] ──────┘      NimBLE + WiFi STA)
                                              │
                                       MQTTS (TLS 8883)
                                       5 Hz (200 ms)
                                              ▼
                                  [EMQX Cloud Serverless]
                                     │               │
                        WSS (8084)   │               │  Data Integration
                        Live Stream  │               │  (Rule SQL → HTTP POST)
                                     ▼               ▼
                      ┌───────────────────┐   ┌─────────────────────┐
                      │  Web Dashboard    │◄──│  Supabase Postgres  │
                      │  (Netlify HTTPS)  │   │  (REST API + RLS)   │
                      │  • Tab Live 5 Hz  │   │  • telemetry_logs   │
                      │  • Tab Analitik   │   │  • trips            │
                      │  • Export CSV     │   │  • cell_voltage_logs│
                      └───────────────────┘   └─────────────────────┘
```

### Skema Simulator Dummy (2 Mikrokontroler — Opsional untuk Uji Lab)

```text
┌────────────────────────────────────┐
│  BOARD 1: ESP32-S3 (Dummy JK BMS)  │
│  Nama : JK-BD6A20S10P              │
│  MAC  : C8:47:8C:E8:D7:41          │─── BLE (0xFFE0 / 0xFFE1) ──┐
│  Data : 20 Sel, V, I, SOC, Bal, T  │                             │
└────────────────────────────────────┘                             ▼
                                                       ┌───────────────────────┐
                                                       │  ESP32-S3 TELEMETRY   │───► EMQX Cloud ──► Supabase & Netlify
                                                       │  (firmware_esp32s3)   │
┌────────────────────────────────────┐                 └───────────────────────┘
│  BOARD 2: ESP32-C3 Mini (Fardriver)│                             ▲
│  Nama : CONTROLDM164               │                             │
│  MAC  : Auto-detect (0xFFE0)       │─── BLE (0xFFE0 / 0xFFEC) ──┘
│  Data : V, I, P, RPM, Spd, Gear, T │
└────────────────────────────────────┘
```

---

## 4. Cara Kerja Sistem

1. **Akuisisi Dual-BLE pada ESP32-S3 Telemetry (`ble_manager.cpp`):**
   - ESP32-S3 bertindak sebagai **Dual BLE Central** (NimBLE native) yang terhubung ke dua perangkat BLE secara bersamaan:
     - **JK BMS (`JK-BD6A20S10P`):** dideteksi melalui MAC `C8:47:8C:E8:D7:41`, mengaktifkan notify `0xFFE1`, mengirim perintah inisialisasi (`0x97`) dan polling (`0x96`) tiap 1 detik, lalu merakit frame 300 byte (*byte-stream sync parser* + verifikasi checksum) untuk mengekstrak tegangan pack, arus, SOC, kapasitas tersisa (Ah), arus balancing, status saklar Chg/Dsg/Bal, suhu MOSFET/T1/T2, dan tegangan 20 sel.
     - **Controller Fardriver (`CONTROLDM164`):** dideteksi otomatis (*auto-detect*) melalui Service `0xFFE0` & Characteristic `0xFFEC` (tahan terhadap MAC Fardriver yang berubah tiap boot), memverifikasi CRC-16 (`init=0x7F3C`, `poly=0xA001`) pada paket 16 byte (`0xE2`, `0xE8`, `0xD6`, `0xF4`) untuk mengekstrak tegangan, arus, daya, RPM, kecepatan, gear, status Reverse/Park, dan suhu controller/motor.
   - Dilengkapi *stall watchdog* (18 detik), manajemen koeksistensi WiFi + BLE (`WIFI_PS_MIN_MODEM`), dan pelaporan status periodik ke Serial Monitor.

2. **Akuisisi Sensor Eksternal (`sensor_can.cpp`):**
   - **GPS GY-NEO6MV2 (UART1, 9600 bps):** parser NMEA native (`$GPRMC`/`$GNRMC` & `$GPGGA`/`$GNGGA`) menghasilkan kecepatan (km/h), koordinat Latitude/Longitude, Altitude (m), jumlah satelit, dan status Fix.
   - **Gyro/IMU SEN0386 / WitMotion (UART2, 115200 bps):** parser biner 11-byte ber-checksum (`0x55 0x51` Akselerasi X/Y/Z, `0x55 0x52` Gyroscope X/Y/Z, `0x55 0x53` Roll/Pitch/Yaw + suhu IMU).
   - **DS18B20 (1-Wire RMT):** pembacaan suhu komponen/lingkungan secara periodik.

3. **Pengiriman Cloud Realtime (`mqtt_cloud.cpp`):**
   - Seluruh data sensor digabung melalui *thread-safe snapshot* (`shared_data.cpp`) dan dikirim langsung via `esp_mqtt_client_publish()` menggunakan **MQTTS (TLS port 8883 + SNI)** ke EMQX Cloud Serverless:
     - `fardriver/telemetry` — setiap **200 ms (5 Hz)**
     - `fardriver/cells` — tegangan individual 20 sel setiap **3 detik**
     - `fardriver/status` — *Last Will & Testament (LWT)* `online`/`offline` (*retained*)

4. **Penyimpanan Otomatis ke Supabase (0 Server Backend):**
   - **EMQX Cloud Data Integration** menjalankan **Rule SQL** pada topik `fardriver/telemetry` dan meneruskan payload JSON via **HTTP POST Connector** ke Supabase PostgREST (`/rest/v1/telemetry_logs`) menggunakan `Secret key` (`apikey`).
   - Database Supabase mengaktifkan **Row Level Security (RLS)** dengan izin `SELECT` (*read-only*) untuk `anon` (Dashboard Netlify) dan `ALL` untuk `service_role` (EMQX Webhook).

5. **Visualisasi & Analitik Web (`web_dashboard/`):**
   - **Tab Live Telemetry:** terhubung langsung ke EMQX Cloud via **MQTT over WSS (port 8084)**, menampilkan indikator status perangkat, rate data (`Hz`), 4 kelompok kartu sensor berkode warna, grafik *realtime* Chart.js (Tegangan/Arus/Daya, Kecepatan/RPM, Suhu, Roll/Pitch/Yaw, Akselerasi, dan Bar Chart 20 Sel Baterai).
   - **Tab Analitik & Riwayat:** mengambil data historis langsung dari **Supabase REST API** (pakai `Publishable / anon key`), menghitung ringkasan energi (Wh, Wh/km, Regen Wh), *cell imbalance* ($\Delta V$ maks/rata-rata), korelasi suhu, dan menyediakan fitur **Unduh CSV** langsung di browser.

---

## 5. Fitur Utama

- **Dual BLE Central Simultan (NimBLE):** Koneksi bersamaan ke JK BMS + Fardriver dengan *auto-reconnect*, *auto-detect* MAC Fardriver, dan *stall watchdog*.
- **Integrasi Multi-Sensor Lengkap:** Fardriver (10 parameter) + JK BMS (14 parameter + 20 tegangan sel) + GPS GY-NEO6MV2 (6 parameter) + Gyro SEN0386 (10 parameter) + DS18B20 (1 parameter).
- **Streaming Realtime 5 Hz:** Update dashboard sangat responsif dengan indikator `Rate (Hz)` dan *throttled chart rendering* (300 ms).
- **Full Online Tanpa Server Backend:** 100% gratis (Netlify + EMQX Cloud Serverless + Supabase Free Tier) tanpa *sleep mode* dan tanpa kartu kredit.
- **Analitik & Ekspor CSV:** Analisis konsumsi energi, regeneratif, ketidakseimbangan sel baterai, grafik historis berdasarkan rentang waktu, serta ekspor CSV siap olah.
- **Keamanan Berlapis:** MQTTS TLS terenkripsi, kredensial MQTT terpisah (ESP32 *publish* vs Dashboard *subscribe-only*), serta Supabase RLS (*read-only* untuk publik, *write* khusus EMQX Webhook).
- **Simulator Dummy 2 Mikrokontroler:** Simulasi siklus berkendara 60 detik lengkap (*Parkir → Akselerasi → Cruise → Regen → Mundur*) pada **ESP32-S3 (JK BMS)** dan **ESP32-C3 Mini (Fardriver)** tanpa modifikasi firmware utama.

---

## 6. Pinout ESP32-S3 Telemetry

Konfigurasi pin didefinisikan di [`firmware_esp32s3/main/app_config.h`](firmware_esp32s3/main/app_config.h):

| Perangkat / Fungsi | Pin ESP32-S3 | Keterangan |
| --- | --- | --- |
| **Gyro SEN0386 TX → ESP32 RX** | `GPIO 5` | UART2 RX (115200 bps) |
| **Gyro SEN0386 RX ← ESP32 TX** | `GPIO 4` | UART2 TX (115200 bps) |
| **GPS GY-NEO6MV2 TX → ESP32 RX** | `GPIO 7` | UART1 RX (9600 bps) |
| **GPS GY-NEO6MV2 RX ← ESP32 TX** | `GPIO 6` | UART1 TX (9600 bps) |
| **DS18B20 Data (1-Wire)** | `GPIO 15` | 1-Wire via RMT *(pasang pull-up 4.7 kΩ ke 3.3V)* |
| **Saklar BLE Fisik *(opsional)*** | `GPIO 12` | `INPUT_PULLUP` (aktif jika `USE_BLE_SWITCH = 1`; default `0` = BLE selalu ON) |
| **JK BMS & Fardriver** | *Nirkabel (BLE)* | Antena 2.4 GHz internal ESP32-S3 |

---

## 7. Struktur Folder Repository

| Folder / File | Deskripsi |
| --- | --- |
| `firmware_esp32s3/` | Firmware utama **ESP32-S3 Telemetry** (ESP-IDF v6.0.1, Flash 16 MB, NimBLE, UART GPS/Gyro, DS18B20, MQTTS) |
| `firmware_dummy_esp32s3/` | **Board Dummy 1 (ESP32-S3):** Emulator BLE JK BMS `JK-BD6A20S10P` (`C8:47:8C:E8:D7:41`) |
| `firmware_dummy_fd_c3/` | **Board Dummy 2 (ESP32-C3 Mini):** Emulator BLE Fardriver `CONTROLDM164` (Service `0xFFE0` / `0xFFEC`) |
| `web_dashboard/` | Frontend statis (`index.html`, `style.css`, `app.js`) siap deploy ke **Netlify** |
| `cloud_backend/` | Skema SQL Supabase (`init_supabase.sql`) & backend FastAPI opsional (`app.py`, `run_local.py`) untuk mode lokal |
| `netlify.toml` | Konfigurasi deployment otomatis Netlify (`publish = "web_dashboard"`) |

---

## 8. Panduan Setup, Build & Deployment

### A. Build & Flash ESP32-S3 Telemetry (ESP-IDF v6.0.1)
1. Sesuaikan kredensial WiFi, EMQX Cloud, dan MAC JK BMS di `firmware_esp32s3/main/app_config.h`.
2. Jalankan di PowerShell Windows (ESP-IDF v6.0.1):
   ```powershell
   cd firmware_esp32s3
   . "C:\Espressif\tools\Microsoft.v6.0.1.PowerShell_profile.ps1"
   idf.py build
   idf.py -p COM9 flash monitor
   ```

### B. Setup Database Supabase & EMQX Cloud Webhook
1. Buat project di [Supabase](https://supabase.com), lalu jalankan seluruh isi [`cloud_backend/init_supabase.sql`](cloud_backend/init_supabase.sql) di **SQL Editor** Supabase (membuat tabel `trips`, `telemetry_logs`, `cell_voltage_logs`, RLS policy, dan `GRANT` untuk `anon` & `service_role`).
2. Di **EMQX Cloud → Data Integration**:
   - Buat **Connector (HTTP Server)** ke `https://<project-ref>.supabase.co/rest/v1/telemetry_logs` dengan **Enable TLS = ON**.
   - Buat **Rule SQL** pada topik `"fardriver/telemetry"` yang memetakan field JSON MQTT ke kolom `telemetry_logs`.
   - Buat **Action (Sink)** metode `POST`, **URL Path** kosong, **Body** kosong, dan tambahkan Headers:
     - `apikey`: `<Supabase Secret Key (sb_secret_...)>`
     - `Prefer`: `return=minimal`

### C. Deploy Web Dashboard ke Netlify
1. Hubungkan repository GitHub ini di [Netlify](https://app.netlify.com) (*Add new site → Import from Git*).
2. Netlify otomatis membaca `netlify.toml` (`publish = "web_dashboard"`, tanpa perintah build).
3. Buka URL Netlify Anda:
   - **Tab Live Telemetry:** masukkan host EMQX Cloud, port `8084`, dan akun MQTT *subscribe-only*.
   - **Tab Analitik & Riwayat:** masukkan **Supabase Project URL** dan **Publishable / `anon` key** lalu klik **Muat Data**.

### D. Menjalankan Simulasi Dummy 2 Mikrokontroler (Opsional)
1. **Flash Board 1 (ESP32-S3 — Dummy JK BMS):**
   ```powershell
   cd firmware_dummy_esp32s3
   . "C:\Espressif\tools\Microsoft.v6.0.1.PowerShell_profile.ps1"
   idf.py -p COMx flash monitor
   ```
2. **Flash Board 2 (ESP32-C3 Mini — Dummy Fardriver):**
   ```powershell
   cd firmware_dummy_fd_c3
   . "C:\Espressif\tools\Microsoft.v6.0.1.PowerShell_profile.ps1"
   idf.py -p COMy flash monitor
   ```
3. Nyalakan kedua board dummy bersamaan dengan **ESP32-S3 Telemetry** (pastikan JK BMS & Fardriver asli dalam keadaan mati agar tidak bentrok MAC).

---

> **Catatan Keamanan:** Jangan pernah meng-commit file `.env` atau meletakkan **Supabase Secret Key (`sb_secret_...`)** di kode frontend (`web_dashboard/`). Gunakan `Publishable / anon key` untuk dashboard dan `Secret key` khusus di EMQX Cloud Webhook.
