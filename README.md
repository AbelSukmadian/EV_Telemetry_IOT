# DOKUMEN SPESIFIKASI TEKNIS & ANALISIS PENGEMBANGAN SISTEM
**Rancang Bangun Sistem Telemetri, Diagnostik, dan Analitik Kendaraan Listrik Berbasis IoT Edge-to-Cloud Sebagai Teknologi Tepat Guna**

---

## 1. Deskripsi Umum Proyek

### 1.1 Latar Belakang Sistem Awal (*Baseline System*)
Purwarupa sistem yang dikembangkan pada ajang kompetisi kendaraan listrik **PLN ICE 2026** merupakan arsitektur sistem tertanam terdistribusi (*distributed embedded system*) yang terdiri dari tiga unit mikrokontroler terpisah. Sistem awal ini mengintegrasikan fungsi kontrol keselamatan kendaraan (*Vehicle Control Unit* / VCU), proteksi tegangan tinggi (*precharge*), serta jembatan akuisisi data nirkabel menuju jaringan kabel industri CAN Bus untuk dipantau melalui antarmuka *dashboard* berbasis web.

### 1.2 Transformasi Menuju Teknologi Tepat Guna (TTG)
Dalam pengembangan tugas ini, sistem awal ditransformasikan dari sistem kontrol bodi kendaraan menjadi **Modul Telemetri Cerdas dan Analitik Data Kendaraan Listrik Berbasis IoT (*Retrofit Edge Gateway*)**.

Nilai utama produk Teknologi Tepat Guna (TTG) ini terletak pada kemampuannya melakukan **akuisisi data non-invasif** terhadap komponen penggerak komersial yang paling banyak digunakan oleh bengkel konversi maupun produsen kendaraan listrik skala kecil-menengah di Indonesia—yaitu *controller* **Fardriver** dan **ANT BMS**. Alih-alih mengganti perangkat keras standar atau membongkar *firmware* internal pabrik yang berisiko menggugurkan garansi dan keselamatan, sistem ini bertindak sebagai perangkat *plug-and-play* berbasis **ESP32-S3** yang menyadap data telemetri Bluetooth Low Energy (BLE), membaca sensor tegangan tinggi eksternal melalui ADC presisi tinggi, menerima ekstensi data melalui CAN Bus, serta mengirimkan seluruh parameter operasional ke *cloud* menggunakan protokol **MQTTS** untuk disimpan ke dalam basis data dan dianalisis secara mendalam.

---

## 2. Arsitektur Sistem & Topologi Komunikasi

### 2.1 Evolusi Arsitektur: Dari Multi-Node ke Single-Board Edge Gateway
Pada sistem awal, pemrosesan dibagi ke dalam tiga papan mikrokontroler berbeda (Node BMS & Precharge, Node Fardriver, dan Node Master VCU) yang saling terhubung melalui jaringan CAN Bus 500 kbps.

Pada rancangan pengembangan tugas ini, seluruh fungsi akuisisi utama dikonsolidasikan ke dalam **satu papan mikrokontroler tunggal ESP32-S3** guna meningkatkan efisiensi biaya produksi (*Bill of Materials*), menyederhanakan instalasi kelistrikan (*wiring*), dan meminimalkan titik kegagalan mekanis akibat getaran kendaraan, dengan tetap mempertahankan antarmuka CAN Bus sebagai jalur penerimaan data (*CAN Receiver*) dari node sensor eksternal.

```
+-------------------------------------------------------------------------+
|                       LAPISAN PERSEPSI & KENDARAAN                      |
|                                                                         |
|  +-----------------+   +-------------------+   +---------------------+  |
|  |     ANT BMS     |   |    Fardriver      |   |  Sensor HV & Node   |  |
|  | (Baterai Pack)  |   | (Motor Controller)|   |   Eksternal (CAN)   |  |
|  +--------+--------+   +---------+---------+   +----+-----------+----+  |
|           | BLE                  | BLE              | Analog    | CAN   |
|           | (GATT FFE0)          | (GATT FFE0)      | (Divider) | 500k  |
+-----------|----------------------|------------------|----------- |------+
            v                      v                  v            v
+-------------------------------------------------------------------------+
|                 LAPISAN EDGE GATEWAY (1x BOARD ESP32-S3)                |
|                                                                         |
|  [ Dual-Client NimBLE Stack ]     [ I2C: ADS1115 ]    [ TWAI CAN RX ]   |
|               |                          |                   |          |
|               +--------------------------+-------------------+          |
|                                          |                              |
|                                          v                              |
|                   [ Core 1: Data Fusion, Validasi & Buffer ]            |
|                                          | (FreeRTOS Critical Section)  |
|                                          v                              |
|                   [ Core 0: WiFi Station & MQTTS Client ]               |
+------------------------------------------|------------------------------+
                                           | MQTTS (TLS Port 8883)
                                           v
+-------------------------------------------------------------------------+
|                     LAPISAN CLOUD & DATA ANALYTICS                      |
|                                                                         |
|                       +-----------------------------+                   |
|                       |    EMQX Cloud MQTT Broker   |                   |
|                       +--------------+--------------+                   |
|                                      |                                  |
|                  +-------------------+-------------------+              |
|                  | WSS (Port 8084)                       | MQTT Sub     |
|                  v                                       v              |
|   +-----------------------------+         +--------------------------+  |
|   |   Real-Time Web Dashboard   |         | Cloud Ingestion Worker   |  |
|   | (fardriver_dashboard_2.html)|         |  (Python / Node-RED)     |  |
|   +-----------------------------+         +------------+-------------+  |
|                                                        |                |
|                                                        v                |
|                                           +--------------------------+  |
|                                           |  Time-Series Database    |  |
|                                           | (InfluxDB / TimescaleDB) |  |
|                                           +------------+-------------+  |
|                                                        |                |
|                                                        v                |
|                                           +--------------------------+  |
|                                           |   Analitik & Visualisasi |  |
|                                           |  (Grafana / Jupyter Py)  |  |
|                                           +--------------------------+  |
+-------------------------------------------------------------------------+
```

### 2.2 Spesifikasi Antarmuka & Protokol Komunikasi
1. **Antarmuka Nirkabel Jarak Dekat (*Vehicle Internal Wireless*):**
   * **Protokol:** Bluetooth Low Energy (BLE 5.0) menggunakan pustaka ringan **NimBLE** dalam mode *Multi-Connection Central*.
   * **Koneksi 1 (ANT BMS):** Terhubung ke alamat MAC spesifik BMS (`Service UUID: 0xFFE0`, `Characteristic UUID: 0xFFE1`) menggunakan metode *active polling* setiap $1000\text{ ms}$.
   * **Koneksi 2 (Fardriver Controller):** Memindai dan terhubung ke layanan *controller* (`Service UUID: 0xFFE0`, `Characteristic UUID: 0xFFEC`) menggunakan metode *asynchronous notification stream*.
2. **Antarmuka Sensor Analog Presisi Tinggi:**
   * **Perangkat:** Eksternal ADC **ADS1115 (16-bit)** melalui bus komunikasi **I2C** (`SDA`/`SCL`).
   * **Fungsi:** Mengukur tegangan tinggi (*High Voltage* / HV) sistem utama melalui rangkaian pembagi tegangan (*voltage divider*) dengan isolasi/pengkondisian sinyal yang aman.
3. **Antarmuka Jaringan Kendaraan (*Fieldbus*):**
   * **Protokol:** **CAN Bus 2.0A (500 kbps)** memanfaatkan periferal internal **TWAI** pada ESP32-S3 yang dipasangkan dengan *transceiver* **SN65HVD230**.
   * **Fungsi:** Berperan sebagai *receiver* (RX) untuk menampung paket data dari modul sensor eksternal tambahan (seperti modul GPS, IMU, atau sensor suhu tambahan) tanpa memodifikasi kode akuisisi utama.
4. **Antarmuka Telemetri Internet (*Cloud Uplink*):**
   * **Protokol:** **MQTTS (MQTT over TLS)** pada port **8883** menuju broker **EMQX Cloud**.
   * **Struktur Topik:**
     * `fardriver/telemetry` (Interval $500\text{ ms}$): Paket JSON berisi parameter dinamis kendaraan, kelistrikan motor, dan status konektivitas node.
     * `fardriver/cells` (Interval $3000\text{ ms}$): Paket JSON array berisi tegangan individual hingga 32 sel baterai dalam satuan milivolt ($\text{mV}$).
     * `fardriver/status` (*Retained* + *Last Will and Testament*): Indikator status koneksi perangkat (`online` / `offline`).

---

## 3. Analisis Cara Kerja Program & Aliran Data

### 3.1 Mekanisme Akuisisi dan Validasi Data (*Data Parsing & Integrity*)
Setiap sumber data memiliki karakteristik paket biner mentah yang berbeda dan memerlukan tahap validasi ketat sebelum diteruskan ke *cloud* agar tidak merusak integritas basis data:

* **Ekstraksi Data ANT BMS (`parseNew`):**
  1. Mikrokontroler mengirimkan paket perintah permintaan sepanjang 10 *byte* (`0x7E 0xA1 ... 0xAA 0x55`) setiap detik.
  2. Paket balasan sepanjang 160 *byte* disusun ulang di dalam buffer dan divalidasi penanda awal (`0x7E 0xA1`) serta penanda akhirnya (`0xAA 0x55`).
  3. Program membaca jumlah sel aktif (validasi rentang $1\text{--}32\text{ sel}$), tegangan total *pack*, arus pengisian/pengosongan (satuan $0,1\text{ A}$), serta suhu MOSFET dan dua sensor termistor baterai.
  4. **Kalkulasi SoC Aktual:** Nilai *State of Charge* (SoC) dihitung secara presisi dari rasio kapasitas tersisa terhadap kapasitas total baterai menggunakan aritmetika 64-bit (`uint64_t`) untuk mencegah *integer overflow*:
     $$\text{SoC} = \left\lfloor \frac{C_{\text{remain}} \times 100}{C_{\text{total}}} \right\rfloor$$
  5. **Validasi Silang (*Cross-Check*):** Program menjumlahkan tegangan seluruh sel individual dan membandingkannya dengan tegangan total *pack*. Jika selisihnya melebihi $5\%$, paket dianggap korup akibat interferensi radio dan langsung dibuang.

* **Ekstraksi Data Fardriver (`processPacket`):**
  1. Setiap paket notifikasi sepanjang 16 *byte* diuji keasliannya menggunakan algoritma **CRC-16 Modbus (`0xA001`)** dengan nilai awal `0x7F3C`. Paket yang gagal melewati uji CRC langsung diabaikan.
  2. Menggunakan tabel pemetaan register (`flash_read_addr`), program memilah tipe data berdasarkan alamat memori:
     * **Alamat `0xE2`:** Mengekstrak status gigi (*gear* 1–3) dari bit ke-2 dan ke-3, status mundur (*reverse*), status parkir (*parking*), serta nilai RPM elektrik mentah (*raw RPM*).
     * **Alamat `0xE8`:** Mengekstrak tegangan DC *bus* dan arus *line* (dengan deteksi otomatis mode *regenerative braking* apabila arus bernilai negatif).
     * **Alamat `0xD6` & `0xF4`:** Mengekstrak suhu internal *controller*, suhu lilitan motor, dan estimasi SoC dari sisi *controller*.
  3. **Konversi Kinematika Kendaraan:** Kecepatan linear kendaraan ($v$ dalam $\text{km/jam}$) dihitung dari RPM elektrik menggunakan parameter jumlah pasangan kutub motor ($P = 20$) dan keliling lingkaran roda ($K_{\text{roda}} = 1,416\text{ m}$):
     $$\text{RPM}_{\text{mekanik}} = \frac{\text{RPM}_{\text{elektrik}}}{P}, \qquad v = \frac{\text{RPM}_{\text{mekanik}} \times K_{\text{roda}} \times 60}{1000}$$

* **Pengkondisian Sinyal Tegangan Tinggi ADS1115:**
  1. Pembacaan mentah ADC 16-bit dikonversi ke tegangan aktual menggunakan konstanta kalibrasi linear ($\text{Gain} = 101,9745$ dan $\text{Offset} = 128,8550$).
  2. Sinyal dilewatkan melalui filter digital **Exponential Moving Average (EMA)** dengan bobot $80\%$ data historis dan $20\%$ pembacaan baru guna meredam riak tegangan (*switching ripple*) dari *inverter* motor:
     $$V_{\text{filtered}}[n] = 0,80 \cdot V_{\text{filtered}}[n-1] + 0,20 \cdot V_{\text{raw}}[n]$$

### 3.2 Manajemen Pemrosesan *Dual-Core* FreeRTOS
Koneksi internet seluler (WiFi *tethering*) dan proses jabat tangan enkripsi TLS (*SSL Handshake*) pada port 8883 bersifat tidak deterministik dan dapat memblokir eksekusi kode selama ratusan milidetik hingga beberapa detik. Untuk menjaga kelancaran akuisisi sensor dan stabilitas koneksi BLE:

* **Core 1 (Application & Acquisition Core):** Menjalankan siklus pembacaan ADS1115, pengosongan antrean CAN Bus RX tanpa pemblokiran (`timeout = 0`), pemrosesan paket notifikasi BLE, serta pemantauan batas waktu (*timeout* $3000\text{ ms}$) untuk menandai status kesehatan masing-masing sumber data (`fd`, `bms`, `pre`).
* **Core 0 (Network & Telemetry Core):** Menjalankan tugas `mqttTask` secara independen untuk menjaga koneksi WiFi, melakukan penyambungan ulang otomatis ke broker EMQX Cloud jika terputus, dan memublikasikan payload JSON secara terjadwal.
* **Sinkronisasi Memori:** Pertukaran struktur data telemetri antar-core diamankan menggunakan *mutex spinlock* (`portENTER_CRITICAL(&telMux)`) sehingga pembacaan oleh Core 0 tidak pernah bertabrakan dengan penulisan data oleh Core 1.

---

## 4. Tujuan dan Urgensi Pengembangan

### 4.1 Tujuan Proyek
1. **Integrasi Akuisisi Multi-Protokol dalam Satu Perangkat:** Menggabungkan pembacaan BLE ganda (BMS dan *Motor Controller*), sensor analog presisi tinggi, dan penerima CAN Bus ke dalam satu *gateway* ESP32-S3 yang ringkas.
2. **Otomatisasi Perekaman Data Berbasis *Cloud*:** Membangun jalur komunikasi MQTTS yang terhubung langsung ke basis data *time-series* di *cloud* sehingga seluruh riwayat perjalanan dan kesehatan komponen terekam otomatis tanpa bergantung pada pembukaan layar aplikasi oleh pengguna.
3. **Penyediaan Sarana Analisis Performa dan Diagnostik EV:** Menghasilkan himpunan data terstruktur untuk menganalisis efisiensi konsumsi energi, profil termal motor/baterai, serta degradasi ketidakseimbangan sel baterai (*cell imbalance*).

### 4.2 Urgensi Sebagai Teknologi Tepat Guna (TTG)
* **Mengatasi Keterbatasan Visibilitas pada EV Konversi & Komersial Terjangkau:** Di Indonesia, ekosistem motor listrik konversi UMKM maupun kendaraan listrik niaga ringan didominasi oleh kombinasi Fardriver dan ANT BMS karena harganya yang kompetitif. Namun, kedua perangkat ini bersifat tertutup dan hanya menyediakan pemantauan jarak dekat melalui aplikasi ponsel masing-masing secara terpisah. Sistem ini menyatukan seluruh data tersebut ke dalam satu platform pemantauan jarak jauh terpadu.
* **Mitigasi Risiko Kerusakan Baterai dan *Overheating*:** Degradasi sel baterai yang tidak merata (*cell drift*) atau kenaikan suhu MOSFET berlebih saat kendaraan menanjak sering kali tidak disadari pengendara hingga menyebabkan pemutusan daya mendadak (*cut-off*) atau kerusakan permanen pada sel litium. Pemantauan *real-time* yang disertai peringatan visual pada *dashboard* memungkinkan deteksi dini sebelum terjadi kegagalan fatal.
* **Efisiensi Biaya untuk Manajemen Armada (*Fleet Management*):** Modul telemetri komersial standar otomotif memiliki harga yang tinggi dan memerlukan integrasi CAN Bus pabrikan. Dengan memanfaatkan ESP32-S3 dan arsitektur IoT terbuka, sistem ini menawarkan solusi berbiaya rendah yang siap diterapkan pada armada operasional kampus, kendaraan logistik jarak pendek, maupun layanan penyewaan kendaraan listrik.

---

## 5. Rencana Pengembangan Sistem (*Development Roadmap*)

Untuk merealisasikan rancangan *single-board* ESP32-S3 hingga tahap penyimpanan basis data dan analisis di *cloud*, pengembangan dibagi ke dalam empat tahapan terstruktur:

### Tahap 1: Konsolidasi Firmware ESP32-S3 (*Radio Coexistence & Unified BLE*)
Menggabungkan kode akuisisi ANT BMS, Fardriver, ADS1115, CAN Bus RX, dan MQTTS ke dalam satu proyek *firmware* ESP32-S3 dengan penyesuaian teknis berikut:
* **Migrasi Penuh ke NimBLE:** Mengubah pustaka BLE Fardriver dari *Bluedroid* (`BLEDevice`) ke **NimBLE** agar kedua koneksi BLE berjalan dalam satu tumpukan memori yang ringan, menghemat puluhan kilobyte SRAM, dan mencegah kegagalan alokasi memori saat TLS aktif.
* **Konfigurasi Software Coexistence WiFi–BLE:** Mengaktifkan pengaturan *coexistence* pada ESP-IDF/Arduino Core dan mengatur parameter *scan window/interval* BLE agar modul radio 2,4 GHz dapat membagi waktu transmisi secara adil antara paket notifikasi BLE dan pengiriman paket WiFi MQTTS.
* **Penyederhanaan Pinout & Penghapusan Logika VCU:** Menghapus logika kendali lampu bodi/sein dari *firmware* utama dan mengalokasikan periferal CAN Bus sepenuhnya dalam mode penerimaan (`TWAI_MODE_NORMAL` dengan filter RX) untuk membaca data dari node eksternal.

### Tahap 2: Mekanisme Ketahanan Data (*Edge Buffering*)
Mengantisipasi kondisi sinyal internet seluler yang terputus sementara saat kendaraan melaju:
* Memanfaatkan **PSRAM internal ESP32-S3** (atau modul penyimpanan lokal *LittleFS* / kartu SD) sebagai antrean penyangga melingkar (*ring buffer*).
* Apabila status `mqtt.connected()` bernilai *false*, paket data tetap dicatat beserta stempel waktu (*timestamp* via sinkronisasi NTP) ke dalam buffer dan dikirimkan secara bertahap (*batch flush*) segera setelah koneksi internet kembali pulih.

### Tahap 3: Pembangunan Layanan *Cloud Ingestion* & Basis Data *Time-Series*
Mengatasi keterbatasan *dashboard* HTML sebelumnya yang hanya menyimpan data sementara di RAM *browser* selama 15 menit:
* **Cloud Worker (Subscriber Permanen):** Menjalankan skrip layanan *backend* (berbasis **Python `paho-mqtt`** atau **Node-RED**) di server *cloud* / VPS yang terus berlangganan ke topik `fardriver/telemetry` dan `fardriver/cells`.
* **Penyimpanan ke Time-Series Database:** Setiap pesan JSON yang masuk divalidasi dan disimpan secara otomatis ke dalam **InfluxDB** atau **PostgreSQL (TimescaleDB)** yang dioptimalkan untuk penulisan data sensor berfrekuensi tinggi dan kueri berbasis rentang waktu.

### Tahap 4: Pengembangan *Dashboard* Historis & Modul Analitik Data
Meningkatkan kapabilitas antarmuka pengguna dan pengolahan data untuk kebutuhan evaluasi tugas:
* **Integrasi Data Historis pada Dashboard:** Menambahkan pemilih rentang tanggal/waktu (*date-time picker*) pada *dashboard* web untuk menarik data rekaman dari basis data melalui REST API, melengkapi tampilan grafik waktu nyata yang sudah ada.
* **Metrik Analitik Kendaraan Listrik:** Mengolah data tersimpan (menggunakan kueri basis data atau skrip analisis Python) untuk menghasilkan indikator performa utama:
  1. **Konsumsi Energi Spesifik ($\text{Wh/km}$):** Integrasi daya sesaat ($V \times I$) terhadap jarak tempuh dari integrasi kecepatan kendaraan.
  2. **Analisis Keseimbangan Sel ($\Delta V_{\text{cell}}$):** Menghitung selisih antara tegangan sel tertinggi dan terendah ($V_{\max} - V_{\min}$) sepanjang siklus pengosongan untuk menilai kesehatan paket baterai (*State of Health*).
  3. **Korelasi Beban Arus terhadap Kenaikan Suhu:** Memetakan hubungan antara lonjakan arus fase/baterai dengan laju kenaikan suhu motor dan MOSFET *controller*.

---

### Ringkasan Alokasi Tugas Perangkat Keras & Lunak Baru

| Komponen / Sub-Sistem | Peran dalam Sistem Pengembangan | Keluaran / Luaran Teknis |
| :--- | :--- | :--- |
| **ESP32-S3 (Single Board)** | Pusat akuisisi *Dual NimBLE* (BMS + Fardriver), pembacaan I2C ADS1115, penerima CAN RX, dan *gateway* MQTTS. | Aliran payload JSON terenkripsi ke EMQX Cloud tiap $500\text{ ms}$ & $3000\text{ ms}$. |
| **Node Eksternal (Opsional via CAN)** | Pengirim data sensor tambahan (misal: GPS kecepatan/lokasi atau sensor suhu tambahan) melalui bus CAN 500 kbps. | Frame CAN standar yang digabungkan ke dalam payload telemetri Master. |
| **EMQX Cloud + Ingestion Worker** | Broker pesan MQTTS dan layanan *subscriber* otomatis yang meneruskan data ke penyimpanan permanen. | Rekaman data terstruktur dengan stempel waktu presisi di *database*. |
| **Time-Series DB + Dashboard** | Penyimpanan data jangka panjang, visualisasi *real-time* & historis, serta pengolahan metrik efisiensi EV. | Grafik tren performa, unduhan dataset riset, dan laporan analisis kesehatan EV. |
