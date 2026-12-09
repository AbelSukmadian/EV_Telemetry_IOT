#include <Arduino.h>
#include "driver/twai.h" // Gunakan library bawaan ESP32 untuk SN65HVD230
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <PubSubClient.h>

// Tentukan Pin TX dan RX untuk modul SN65HVD230 (Sesuaikan dengan wiring Anda)
#define CAN_TX_PIN 9
#define CAN_RX_PIN 10

#define R1 4
#define R2 5
#define R3 6
#define R4 7  // RTD 1 (Lampu RTD)
#define R5 15 // SEN KANAN
#define R6 16 // SEN KIRI
#define R7 17 // LAMPU MUNDUR
#define R8 18 // LAMPU REM

#define IN1 8  // HAZARD
#define IN2 11 // RTD
#define IN3 12 // SEN KIRI
#define IN4 13 // SEN KANAN
#define IN5 14 // LAMPU REM
#define IN6 21 // SAKLAR FISIK LAMPU MUNDUR

// Variabel untuk Blinker (Sen & Hazard)
unsigned long blinkTimer = 0;
bool blinkState = false;

// Variabel untuk Tombol RTD (Tahan 1 Detik)
unsigned long rtdPressTime = 0;
bool rtdState = false;
bool rtdHandled = false;

// Variabel CAN Bus
#define CAN_ID_HV 0x102
#define CAN_ID_FARDRIVER 0x300  // ID CAN dari receiver Fardriver
#define HV_BLINK_V 72.0f        // di atas tegangan ini lampu RTD berkedip
#define CAN_TIMEOUT_MS 1000     // jika tidak ada data CAN selama ini -> anggap hilang

float hvVoltage = 0.0;
unsigned long lastHvMs = 0;

bool isReverseCAN = false;      // Status mundur dari CAN
unsigned long lastFardriverMs = 0;

// ====================== KONFIGURASI WIFI & MQTT (fungsi master) ======================
#define WIFI_SSID    "BOLT!Super4G-JF9B"
#define WIFI_PASS    "gj553eir"

#define MQTT_HOST    "zaec7100.ala.asia-southeast1.emqxsl.com"
#define MQTT_PORT    8883
#define MQTT_USER    "esp32-device"
#define MQTT_PASS    "12345678"

#define TOPIC_DATA   "fardriver/telemetry"
#define TOPIC_STATUS "fardriver/status"
#define TOPIC_CELLS  "fardriver/cells"     // tegangan tiap sel baterai (dikirim tiap 3 detik)

#define PUBLISH_MS       500
#define TEL_TIMEOUT_MS   3000   // node dianggap mati jika tidak ada frame selama ini
#define BMS_TIMEOUT_MS   3000   // node BMS mengirim sekitar 1 detik sekali
#define CELLS_MS         3000   // tegangan tiap sel dikirim tiap 3 detik

// ====================== FORMAT FRAME CAN FARDRIVER ======================
// Dari node Fardriver BLE (Fardriver_data_can.ino)
struct __attribute__((packed)) Frame300 { uint16_t volt10; int16_t cur10; int16_t rpm; uint8_t speed; uint8_t drive; };
struct __attribute__((packed)) Frame301 { uint8_t ctrlT; uint8_t motT; uint8_t soc; };
// Dari node precharge (precharge_bacabms.ino)
struct __attribute__((packed)) Frame102 { uint16_t hv10; uint8_t relay; };

// ====================== FORMAT FRAME CAN ANT BMS ======================
struct __attribute__((packed)) BmsFrame200 { uint16_t vTotal10; int32_t current10; uint8_t soc; uint8_t cells; };
struct __attribute__((packed)) BmsFrame201 { int16_t tMosfet; int16_t t1; int16_t t2; uint16_t pad; };
struct __attribute__((packed)) BmsCellFrame { uint8_t index; uint16_t c1; uint16_t c2; uint16_t c3; uint8_t pad; };

// ====================== DATA TERAKHIR (SHARED MEMORY) ======================
struct Telemetry {
  // Data Fardriver
  float   volt = 0, cur = 0, speed = 0, hv = 0;
  uint16_t rpm = 0;
  int16_t ctrlT = 0, motT = 0;
  uint8_t soc = 0, gear = 0, status = 0, relay = 0;

  // Data ANT BMS
  float bms_volt = 0, bms_cur = 0;
  uint8_t bms_soc = 0, bms_cells = 0;
  int16_t bms_tMosfet = 0, bms_t1 = 0, bms_t2 = 0;
  uint16_t bms_cell_volt[32] = {0}; 
};

Telemetry tel; 
volatile uint32_t lastFdMs  = 0;   // waktu frame Fardriver terakhir (0x100-0x102)
volatile uint32_t lastBmsMs = 0;   // waktu frame BMS terakhir (0x200-0x202)
volatile uint32_t lastPreMs = 0;   // waktu frame HV/precharge terakhir (0x102)
portMUX_TYPE telMux = portMUX_INITIALIZER_UNLOCKED;


// ====================== PARSING CAN UNTUK TELEMETRI (dipanggil dari loop) ======================
void parseTelemetry(const twai_message_t& m) {
  if (m.rtr) return;
  portENTER_CRITICAL(&telMux);

      // --- Parsing Fardriver (ID 0x300 & 0x301) ---
      if (m.identifier == 0x300 && m.data_length_code >= sizeof(Frame300)) {
        Frame300 f; memcpy(&f, m.data, sizeof(f));
        tel.volt = f.volt10 / 10.0f;  tel.cur = f.cur10 / 10.0f;
        tel.rpm = f.rpm;              tel.speed = f.speed;
        tel.gear = f.drive & 0x03;    tel.status = f.drive;   // bit4 = mundur, bit5 = parking
        lastFdMs = millis();
      } else if (m.identifier == 0x301 && m.data_length_code >= sizeof(Frame301)) {
        Frame301 f; memcpy(&f, m.data, sizeof(f));
        tel.ctrlT = f.ctrlT; tel.motT = f.motT; tel.soc = f.soc;
        lastFdMs = millis();
      }

      // --- Parsing HV & Relay Precharge (ID 0x102) ---
      else if (m.identifier == 0x102 && m.data_length_code >= sizeof(Frame102)) {
        Frame102 f; memcpy(&f, m.data, sizeof(f));
        tel.hv = f.hv10 / 10.0f; tel.relay = f.relay;
        lastPreMs = millis();
      }

      // --- Parsing ANT BMS ---
      else if (m.identifier == 0x200 && m.data_length_code >= sizeof(BmsFrame200)) {
        BmsFrame200 f; memcpy(&f, m.data, sizeof(f));
        tel.bms_volt = f.vTotal10 / 10.0f;
        tel.bms_cur = f.current10 / 10.0f;
        tel.bms_soc = f.soc;
        tel.bms_cells = f.cells;
        lastBmsMs = millis();
      } else if (m.identifier == 0x201 && m.data_length_code >= sizeof(BmsFrame201)) {
        BmsFrame201 f; memcpy(&f, m.data, sizeof(f));
        tel.bms_tMosfet = f.tMosfet;
        tel.bms_t1 = f.t1;
        tel.bms_t2 = f.t2;
        lastBmsMs = millis();
      } else if (m.identifier == 0x202 && m.data_length_code >= sizeof(BmsCellFrame)) {
        BmsCellFrame f; memcpy(&f, m.data, sizeof(f));
        int baseIndex = f.index * 3;
        
        if (baseIndex < 32)     tel.bms_cell_volt[baseIndex] = f.c1;
        if (baseIndex + 1 < 32) tel.bms_cell_volt[baseIndex + 1] = f.c2;
        if (baseIndex + 2 < 32) tel.bms_cell_volt[baseIndex + 2] = f.c3;
        lastBmsMs = millis();
      }
      
  portEXIT_CRITICAL(&telMux);
}

// ====================== MQTT ======================
WiFiClientSecure net;
PubSubClient mqtt(net);

void connectMqtt() {
  static uint32_t lastTry = 0;
  if (WiFi.status() != WL_CONNECTED) return;
  if (millis() - lastTry < 5000) return;
  lastTry = millis();

  String clientId = "esp32-master-" + String((uint32_t)ESP.getEfuseMac(), HEX);
  Serial.print("Menghubungkan MQTT... ");
  if (mqtt.connect(clientId.c_str(), MQTT_USER, MQTT_PASS, TOPIC_STATUS, 1, true, "offline")) {
    Serial.println("OK");
    mqtt.publish(TOPIC_STATUS, "online", true);
  } else {
    Serial.printf("gagal (rc=%d)\n", mqtt.state());
  }
}

// Salin data terakhir dengan aman, sekaligus cek apakah tiap node masih mengirim
void copyData(Telemetry& t, bool& fdOk, bool& bmsOk, bool& preOk) {
  uint32_t lastFd, lastBms, lastPre;
  portENTER_CRITICAL(&telMux);
  t = tel;
  lastFd  = lastFdMs;
  lastBms = lastBmsMs;
  lastPre = lastPreMs;
  portEXIT_CRITICAL(&telMux);

  fdOk  = (lastFd  != 0) && (millis() - lastFd  < TEL_TIMEOUT_MS);
  bmsOk = (lastBms != 0) && (millis() - lastBms < BMS_TIMEOUT_MS);
  preOk = (lastPre != 0) && (millis() - lastPre < TEL_TIMEOUT_MS);
}

// Data penting (Fardriver + BMS) -> dikirim cepat, tiap PUBLISH_MS
void publishTelemetry() {
  Telemetry t;
  bool fdOk, bmsOk, preOk;
  copyData(t, fdOk, bmsOk, preOk);

  char buf[512];
  snprintf(buf, sizeof(buf),
    "{\"can\":%d,\"fd\":%d,\"bms\":%d,\"pre\":%d,\"ble\":%d,\"fresh\":%d,\"rev\":%d,\"park\":%d,\"v\":%.1f,\"a\":%.1f,\"spd\":%.1f,\"rpm\":%u,"
    "\"tc\":%d,\"tm\":%d,\"soc\":%u,\"gear\":%u,\"hv\":%.1f,\"relay\":%u,"
    "\"bms_v\":%.1f,\"bms_a\":%.1f,\"bms_soc\":%u,\"bms_tm\":%d,\"bms_t1\":%d,\"bms_t2\":%d}",
    (fdOk || bmsOk || preOk), fdOk, bmsOk, preOk, fdOk, fdOk, (t.status & 0x10) ? 1 : 0, (t.status & 0x20) ? 1 : 0,
    t.volt, t.cur, t.speed, t.rpm, t.ctrlT, t.motT, t.soc, t.gear, t.hv, t.relay,
    t.bms_volt, t.bms_cur, t.bms_soc, t.bms_tMosfet, t.bms_t1, t.bms_t2);

  bool ok = mqtt.publish(TOPIC_DATA, buf);
  Serial.printf("%s (Length: %u)\n", ok ? "TX OK" : "TX GAGAL", (unsigned)strlen(buf));
}

// Tegangan tiap sel (mV) -> berubah lambat, jadi dikirim lebih jarang, tiap CELLS_MS
void publishCells() {
  Telemetry t;
  bool fdOk, bmsOk, preOk;
  copyData(t, fdOk, bmsOk, preOk);
  if (!bmsOk || t.bms_cells == 0) return;      // BMS mati / belum ada data sel

  char buf[400];
  int n = snprintf(buf, sizeof(buf), "{\"cells\":[");
  int maxCells = (t.bms_cells > 32) ? 32 : t.bms_cells;
  for (int i = 0; i < maxCells; i++) {
    n += snprintf(buf + n, sizeof(buf) - n, "%u%s",
                  t.bms_cell_volt[i], (i == maxCells - 1) ? "" : ",");
  }
  snprintf(buf + n, sizeof(buf) - n, "]}");

  mqtt.publish(TOPIC_CELLS, buf);
}

// ====================== TASK MQTT (core 0, terpisah dari loop lampu/relay) ======================
// WiFi & koneksi TLS bisa memblokir beberapa detik, jadi dijalankan di task sendiri
// supaya lampu sen, RTD, rem, dan mundur di loop() tidak ikut tertahan.
void mqttTask(void*) {
  uint32_t lastPub = 0, lastCellsPub = 0, lastDbg = 0;

  for (;;) {
    if (millis() - lastDbg >= 2000) {
      lastDbg = millis();
      Serial.printf("CAN -> Fardriver: %s | BMS: %s | Precharge: %s\n",
                    (lastFdMs  && millis() - lastFdMs  < TEL_TIMEOUT_MS) ? "OK" : "TIDAK ADA",
                    (lastBmsMs && millis() - lastBmsMs < BMS_TIMEOUT_MS) ? "OK" : "TIDAK ADA",
                    (lastPreMs && millis() - lastPreMs < TEL_TIMEOUT_MS) ? "OK" : "TIDAK ADA");
    }

    if (WiFi.status() != WL_CONNECTED) {
      vTaskDelay(pdMS_TO_TICKS(500));
      continue;
    }

    if (!mqtt.connected()) {
      connectMqtt();
      vTaskDelay(pdMS_TO_TICKS(50));
      continue;
    }

    mqtt.loop();

    if (millis() - lastPub >= PUBLISH_MS) {
      lastPub = millis();
      publishTelemetry();
    }
    if (millis() - lastCellsPub >= CELLS_MS) {
      lastCellsPub = millis();
      publishCells();
    }

    vTaskDelay(pdMS_TO_TICKS(10));
  }
}

void setup() {
  Serial.begin(115200);

  // ---------------------------------------------------------
  // INISIALISASI TWAI (CAN BUS) UNTUK SN65HVD230
  // ---------------------------------------------------------
  twai_general_config_t g_config = TWAI_GENERAL_CONFIG_DEFAULT((gpio_num_t)CAN_TX_PIN, (gpio_num_t)CAN_RX_PIN, TWAI_MODE_NORMAL);
  g_config.rx_queue_len = 50; // frame BMS datang bergelombang
  twai_timing_config_t t_config = TWAI_TIMING_CONFIG_500KBITS(); // Samakan speed 500kbps
  twai_filter_config_t f_config = TWAI_FILTER_CONFIG_ACCEPT_ALL();
  
  if (twai_driver_install(&g_config, &t_config, &f_config) == ESP_OK && twai_start() == ESP_OK) {
    Serial.println("TWAI (CAN) Siap.");
  } else {
    Serial.println("TWAI (CAN) GAGAL dimulai!");
  }

  // Set pin relay sebagai OUTPUT dan matikan di awal (Active LOW)
  int pinRelay[] = {R1, R2, R3, R4, R5, R6, R7, R8};
  for (int i = 0; i < 8; i++) {
    pinMode(pinRelay[i], OUTPUT);
    digitalWrite(pinRelay[i], HIGH); 
  }

  // Set pin input dengan internal pull-up
  pinMode(IN1, INPUT_PULLUP);
  pinMode(IN2, INPUT_PULLUP);
  pinMode(IN3, INPUT_PULLUP);
  pinMode(IN4, INPUT_PULLUP);
  pinMode(IN5, INPUT_PULLUP);
  pinMode(IN6, INPUT_PULLUP); // Tambahan inisialisasi input saklar mundur

  // ---------------------------------------------------------
  // WIFI & MQTT (fungsi master) - berjalan di task terpisah
  // ---------------------------------------------------------
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_SSID, WIFI_PASS);

  net.setInsecure();
  mqtt.setServer(MQTT_HOST, MQTT_PORT);
  mqtt.setBufferSize(1024);

  xTaskCreatePinnedToCore(mqttTask, "mqtt", 12288, nullptr, 1, nullptr, 0);
}

void loop() {
  unsigned long currentMillis = millis();

  // ---------------------------------------------------------
  // 0. BACA DATA CAN BUS 
  // ---------------------------------------------------------
  twai_message_t rx_msg;
  // Kosongkan seluruh antrean RX tanpa memblokir (timeout 0)
  while (twai_receive(&rx_msg, 0) == ESP_OK) {
    parseTelemetry(rx_msg); // salin data node lain untuk dikirim ke MQTT
    if (rx_msg.identifier == CAN_ID_HV && rx_msg.data_length_code >= 2) {
      // Data HV dari precharge node
      uint16_t hv10 = rx_msg.data[0] | (rx_msg.data[1] << 8);
      hvVoltage = hv10 / 10.0f;
      lastHvMs = currentMillis;
    } 
    else if (rx_msg.identifier == CAN_ID_FARDRIVER && rx_msg.data_length_code >= 8) {
      // Data Status dari Fardriver BLE receiver
      uint8_t driveStatus = rx_msg.data[7];
      isReverseCAN = (driveStatus & (1 << 4)) != 0; // Ekstrak bit ke-4 (Reverse)
      lastFardriverMs = currentMillis;
    }
  }

  // Timeout Data CAN: Jika terputus, nol-kan variabel
  if (lastHvMs == 0 || currentMillis - lastHvMs > CAN_TIMEOUT_MS) {
    hvVoltage = 0.0f;
  }
  if (lastFardriverMs == 0 || currentMillis - lastFardriverMs > CAN_TIMEOUT_MS) {
    isReverseCAN = false;
  }

  // Pulihkan CAN jika bus-off
  twai_status_info_t st;
  if (twai_get_status_info(&st) == ESP_OK && st.state == TWAI_STATE_BUS_OFF) {
    twai_initiate_recovery();
  } else if (st.state == TWAI_STATE_STOPPED) {
    twai_start();
  }

  // ---------------------------------------------------------
  // 1. LOGIKA BLINKER (1 Detik: 500ms ON, 500ms OFF)
  // ---------------------------------------------------------
  if (currentMillis - blinkTimer >= 500) { 
    blinkState = !blinkState; 
    blinkTimer = currentMillis;
  }

  // ---------------------------------------------------------
  // 2. LOGIKA KONTROL SEN KIRI, KANAN, & HAZARD
  // ---------------------------------------------------------
  bool hazardActive = (digitalRead(IN1) == LOW);
  bool senKiriActive = (digitalRead(IN3) == LOW);
  bool senKananActive = (digitalRead(IN4) == LOW);

  if (hazardActive) {
    digitalWrite(R5, blinkState ? LOW : HIGH);
    digitalWrite(R6, blinkState ? LOW : HIGH);
  } else {
    if (senKiriActive) digitalWrite(R6, blinkState ? LOW : HIGH);
    else digitalWrite(R6, HIGH); 

    if (senKananActive) digitalWrite(R5, blinkState ? LOW : HIGH);
    else digitalWrite(R5, HIGH); 
  }

  // ---------------------------------------------------------
  // 3. LOGIKA TOMBOL RTD (TAHAN 1 DETIK UNTUK TOGGLE)
  // ---------------------------------------------------------
  bool currentRtdRead = digitalRead(IN2);

  if (currentRtdRead == LOW) {
    if (!rtdHandled && (currentMillis - rtdPressTime >= 1000)) {
      rtdState = !rtdState; 
      rtdHandled = true;    
      Serial.println(rtdState ? "RTD ON" : "RTD OFF");
    }
  } else {
    rtdPressTime = currentMillis; 
    rtdHandled = false; 
  }

  // EKSEKUSI RELAY RTD (R1 & R4)
  if (rtdState) {
    digitalWrite(R1, LOW);
  } else {
    digitalWrite(R1, HIGH);
  }

  if (rtdState) {
    digitalWrite(R4, LOW);                      // RTD sudah aktif -> lampu solid
  } else if (hvVoltage > HV_BLINK_V) {
    digitalWrite(R4, blinkState ? LOW : HIGH);  // RTD belum aktif & HV > 72V -> berkedip
  } else {
    digitalWrite(R4, HIGH);                     // RTD mati & HV rendah -> lampu mati
  }

  // ---------------------------------------------------------
  // 4. LOGIKA KONTROL LAMPU REM
  // ---------------------------------------------------------
  if (digitalRead(IN5) == LOW) {
    digitalWrite(R8, HIGH);  // Perbaikan Active LOW
  } else {
    digitalWrite(R8, LOW); 
  }

  // ---------------------------------------------------------
  // 5. LOGIKA KONTROL LAMPU MUNDUR (R7)
  // ---------------------------------------------------------
  bool switchMundurActive = (digitalRead(IN6) == LOW); 
  
  // Lampu hidup jika mendapat instruksi dari CAN bus ATAU saklar fisik (IN6)
  if (isReverseCAN || switchMundurActive) {
    digitalWrite(R7, LOW);  // Relay Active LOW
  } else {
    digitalWrite(R7, HIGH); 
  }
}