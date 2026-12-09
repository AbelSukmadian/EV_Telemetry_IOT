/****************************************************************************
 * ESP32-S3: BLE ANT BMS to CAN + Relay Precharge (ADS1115)
 * 
 * Gabungan Program:
 *  1. BLE to CAN untuk ANT BMS (Frame 0x200, 0x201, 0x202)
 *  2. Pembacaan HV via ADS1115 dan kontrol Relay Precharge (Frame 0x102)
 ****************************************************************************/

#include <Arduino.h>
#include <NimBLEDevice.h>
#include <vector>
#include "driver/twai.h"
#include <Adafruit_ADS1X15.h>
#include <Wire.h>

// ====================== KONFIGURASI PIN ======================
#define PIN_CAN_TX 5
#define PIN_CAN_RX 6
#define PIN_RELAY_1 3
#define PIN_RELAY_2 8
#define PIN_SDA 9
#define PIN_SCL 10
#define PIN_BLE_SW 4          // saklar ke GND: ON (tersambung GND) = Bluetooth aktif
#define BLE_SW_ON LOW         // ganti ke HIGH jika logikanya mau dibalik

// ====================== KONFIGURASI BLE ANT BMS ======================
static const char* BMS_MAC = "20:A1:11:02:23:45"; 
static NimBLEUUID SVC("ffe0"), CHR("ffe1");
static uint8_t REQ_NEW[] = {0x7E,0xA1,0x01,0x00,0x00,0xBE,0x18,0x55,0xAA,0x55};

// ====================== KONFIGURASI PRECHARGE & HV ======================
#define HV_GAIN 101.9745f
#define HV_OFFSET 128.8550f
#define HV_ON_V 60.0f             // di atas ini -> mulai precharge
#define HV_OFF_V 57.0f            // di bawah ini -> matikan semua (histeresis)
#define PRECHARGE_MS 1000         // lama precharge sebelum relay 2 dilepas
#define UNDERVOLT_DEBOUNCE_MS 800 // lama tegangan harus drop konsisten sebelum cut off
#define CAN_ID_HV 0x102
#define CAN_INTERVAL_MS 100       // interval kirim tegangan HV

// ====================== VARIABEL GLOBAL BERSAMA ======================
// Variabel BLE
NimBLEClient* client = nullptr;
NimBLERemoteCharacteristic* chr = nullptr;
std::vector<uint8_t> buf;
uint32_t lastByteMs = 0;
bool bleEnabled = true;          // status Bluetooth dari saklar

// Variabel Precharge
volatile float hvVolt = 0;       // tegangan HV (V)
volatile uint8_t relayState = 0; // 0=IDLE, 1=PRECHARGE, 2=SELESAI

// ====================== FORMAT FRAME CAN ======================
struct __attribute__((packed)) BmsFrame200 { 
  uint16_t vTotal10; 
  int32_t current10; 
  uint8_t soc; 
  uint8_t cells; 
};

struct __attribute__((packed)) BmsFrame201 { 
  int16_t tMosfet; 
  int16_t t1; 
  int16_t t2; 
  uint16_t pad; 
};

struct __attribute__((packed)) BmsCellFrame { 
  uint8_t index; 
  uint16_t c1; 
  uint16_t c2; 
  uint16_t c3; 
  uint8_t pad; 
};

struct __attribute__((packed)) FrameHV {
  uint16_t hv10;
  uint8_t relay;
};

// ====================== FUNGSI HELPER (LITTLE ENDIAN) ======================
static uint16_t le16(const uint8_t* p, int o) { return (p[o+1] << 8) | p[o]; }
static int32_t  le32(const uint8_t* p, int o) {
  return (int32_t)((uint32_t)p[o+3]<<24 | p[o+2]<<16 | p[o+1]<<8 | p[o]);
}

// Fungsi transmit CAN terpadu
void sendCanFrame(uint32_t id, const void* data, uint8_t len) {
  twai_message_t msg = {};
  msg.identifier = id;
  msg.extd = 0; 
  msg.rtr = 0;
  msg.data_length_code = len;
  memcpy(msg.data, data, len);
  twai_transmit(&msg, pdMS_TO_TICKS(10));
}

template <typename T> void sendCAN(uint32_t id, const T &payload) {
  sendCanFrame(id, &payload, sizeof(T));
}

// ====================== PARSING PROTOKOL BLE BARU ======================
void parseNew(const std::vector<uint8_t>& f) {
  const uint8_t* d = f.data();
  // Frame baru berukuran 160 byte
  if (f.size() < 150) return;

  uint8_t totalCells = d[9];          
  if (totalCells < 1 || totalCells > 32) {
    Serial.printf("Frame dibuang: jumlah sel %d tidak valid\n", totalCells);
    return;
  }
  
  uint16_t vTotal10 = le16(d, 82) / 10;   // 7418 -> 741 (74.1 V)

  // --- 1. KALKULASI SOC MANUAL (Meniru Aplikasi Resmi) ---
  uint32_t capTotal = le32(d, 94);   // Kapasitas Total
  uint32_t capRemain = le32(d, 98);  // Kapasitas Tersisa
  uint8_t soc = 0;
  
  if (capTotal > 0) {
    // Gunakan 100ULL untuk mencegah overflow saat perkalian
    soc = (uint8_t)((capRemain * 100ULL) / capTotal);
  } else {
    soc = d[88]; // Fallback ke persentase mentah jika kapasitas tidak terbaca
  }                 
  
  int16_t t1 = (int16_t)le16(d, 74);
  int16_t t2 = (int16_t)le16(d, 76);
  int16_t tMosfet = (int16_t)le16(d, 78);

  // Arus BMS ada di offset 84 (int32, satuan 0.1 A)
  int32_t current10 = (int16_t)le16(d, 84);
  // Debug: daya di offset 106 (W) harusnya ~ tegangan x arus
  Serial.printf("Arus: %.1f A | Daya(106): %d W\n", current10 / 10.0f, (int)le32(d, 106));

  int cellOffsetBase = 34; 

  // Validasi Tegangan Sel vs Pack
  uint32_t sumMv = 0;
  for (int i = 0; i < totalCells; i++) sumMv += le16(d, cellOffsetBase + i * 2);
  
  float packV = le16(d, 82) / 100.0f; // 74.18 V
  float cellsV = sumMv / 1000.0f;     // ~74.17 V
  
  if (fabsf(cellsV - packV) > packV * 0.05f) { 
    Serial.printf("PERINGATAN: jumlah sel %.2f V != pack %.2f V\n", cellsV, packV);
    return;   
  }

  // 1. Kirim Frame 0x200 (General)
  BmsFrame200 f200 = { vTotal10, current10, soc, totalCells };
  sendCAN(0x200, f200);

  // 2. Kirim Frame 0x201 (Suhu)
  BmsFrame201 f201 = { tMosfet, t1, t2, 0 };
  sendCAN(0x201, f201);

  // 3. Kirim Frame 0x202 (Multiplexing Tegangan Sel)
  for (int i = 0; i < totalCells; i += 3) {
    BmsCellFrame fCell = {0};
    fCell.index = i / 3;
    
    if (i < totalCells)     fCell.c1 = le16(d, cellOffsetBase + i * 2);
    if (i + 1 < totalCells) fCell.c2 = le16(d, cellOffsetBase + (i + 1) * 2);
    if (i + 2 < totalCells) fCell.c3 = le16(d, cellOffsetBase + (i + 2) * 2);
    
    sendCAN(0x202, fCell);
    vTaskDelay(pdMS_TO_TICKS(2));
  }
}

// ====================== PENANGANAN BLE BMS ======================
void handleFrame() {
  if (buf.size() < 10) return;
  
  if (buf[0]==0x7E && buf[1]==0xA1 && 
      buf[buf.size()-2]==0xAA && buf[buf.size()-1]==0x55) {
    
    Serial.print("RX NEW: ");
    for (auto b : buf) Serial.printf("%02X ", b);
    Serial.println();
    Serial.printf("(%d byte, HV dari ADS = %.1f V)\n", (int)buf.size(), (float)hvVolt);

    parseNew(buf); 
    buf.clear();
  }
}

void onNotify(NimBLERemoteCharacteristic*, uint8_t* data, size_t len, bool) {
  uint32_t now = millis();
  bool isStart = (len >= 2 && data[0]==0x7E && data[1]==0xA1);
  
  if (isStart || (now - lastByteMs) > 1000) buf.clear();
  
  lastByteMs = now;
  buf.insert(buf.end(), data, data + len);
  handleFrame();
}

bool connectBms() {
  if (!client) client = NimBLEDevice::createClient();

  NimBLEAddress addr(std::string(BMS_MAC), BLE_ADDR_PUBLIC);
  if (!client->connect(addr)) return false;

  auto* svc = client->getService(SVC);
  if (!svc) { client->disconnect(); return false; }
  
  chr = svc->getCharacteristic(CHR);
  if (!chr || !chr->canNotify()) { chr = nullptr; client->disconnect(); return false; }
  
  if (chr->subscribe(true, onNotify)) return true;

  chr = nullptr;
  client->disconnect();
  return false;
}

// ====================== TASK 1: RELAY PRECHARGE ======================
void relayTask(void *) {
  Adafruit_ADS1115 ads;
  bool adsOk = ads.begin(0x48);
  if (!adsOk)
    Serial.println("ADS1115 TIDAK ditemukan! Relay dinonaktifkan.");
  else
    ads.setGain(GAIN_TWOTHIRDS);

  uint32_t tStart = 0;
  uint32_t tUnderVolt = 0;
  uint32_t tOverVolt = 0;
  float filteredHv = 0.0f;

  for (;;) {
    if (adsOk) {
      int16_t rawAdc = ads.readADC_SingleEnded(0);

      if (rawAdc > 5 || relayState == 0) {
        float vAdc = ads.computeVolts(rawAdc);
        float rawHv = max(0.0f, vAdc * HV_GAIN - HV_OFFSET);

        if (filteredHv < 1.0f) {
          filteredHv = rawHv;
        } else {
          filteredHv = (filteredHv * 0.80f) + (rawHv * 0.20f);
        }
        hvVolt = filteredHv;

        if (filteredHv <= HV_OFF_V) {
          tOverVolt = 0;
          if (tUnderVolt == 0) {
            tUnderVolt = millis(); 
          } else if (millis() - tUnderVolt >= UNDERVOLT_DEBOUNCE_MS) {
            if (relayState != 0) {
              digitalWrite(PIN_RELAY_1, LOW);
              digitalWrite(PIN_RELAY_2, HIGH);
              relayState = 0;
            }
          }
        } else {
          tUnderVolt = 0; 

          if (relayState == 0 && filteredHv >= HV_ON_V) {
            if (tOverVolt == 0) {
              tOverVolt = millis();
            } else if (millis() - tOverVolt >= 200) {
              digitalWrite(PIN_RELAY_1, HIGH);
              tStart = millis();
              relayState = 1;
              tOverVolt = 0;
            }
          } else {
            tOverVolt = 0;
          }

          if (relayState == 1 && millis() - tStart >= PRECHARGE_MS) {
            digitalWrite(PIN_RELAY_2, LOW);
            relayState = 2;
          }
        }
      }
    }
    vTaskDelay(pdMS_TO_TICKS(20));
  }
}

// ====================== TASK 2: CAN ======================
void canTask(void *) {
  uint32_t lastPrint = 0;

  for (;;) {
    FrameHV f = {(uint16_t)(hvVolt * 10.0f), relayState};
    sendCAN(CAN_ID_HV, f);

    if (millis() - lastPrint >= 1000) {
      lastPrint = millis();
      Serial.printf("HV:%.1fV relay:%d\n", (float)hvVolt, relayState);
    }

    // Pemulihan otomatis jika CAN bus-off (dipusatkan di sini)
    uint32_t alerts;
    while (twai_read_alerts(&alerts, 0) == ESP_OK) {
      if (alerts & TWAI_ALERT_BUS_OFF)       twai_initiate_recovery();
      if (alerts & TWAI_ALERT_BUS_RECOVERED) twai_start();
    }

    vTaskDelay(pdMS_TO_TICKS(CAN_INTERVAL_MS));
  }
}

// ====================== SETUP ======================
void setup() {
  Serial.begin(115200);

  // Inisialisasi Relay (hindari glitch)
  digitalWrite(PIN_RELAY_1, LOW);
  digitalWrite(PIN_RELAY_2, HIGH);
  pinMode(PIN_RELAY_1, OUTPUT);
  pinMode(PIN_RELAY_2, OUTPUT);
  pinMode(PIN_BLE_SW, INPUT_PULLUP);
  bleEnabled = (digitalRead(PIN_BLE_SW) == BLE_SW_ON);

  // Inisialisasi I2C untuk ADS1115
  Wire.begin(PIN_SDA, PIN_SCL);

  // Inisialisasi CAN (TWAI) Terpadu
  twai_general_config_t g = TWAI_GENERAL_CONFIG_DEFAULT((gpio_num_t)PIN_CAN_TX, (gpio_num_t)PIN_CAN_RX, TWAI_MODE_NORMAL);
  g.tx_queue_len = 20;  // Diperbesar untuk buffer BMS BLE burst data
  g.alerts_enabled = TWAI_ALERT_BUS_OFF | TWAI_ALERT_BUS_RECOVERED;
  twai_timing_config_t t = TWAI_TIMING_CONFIG_500KBITS();
  twai_filter_config_t f = TWAI_FILTER_CONFIG_ACCEPT_ALL();
  
  if (twai_driver_install(&g, &t, &f) == ESP_OK && twai_start() == ESP_OK) {
    Serial.println("CAN (TWAI) siap (500 kbps).");
  } else {
    Serial.println("CAN GAGAL dimulai!");
  }

  // Inisialisasi BLE
  NimBLEDevice::init("");
  Serial.println("Menunggu koneksi ke ANT BMS...");

  // Membuat FreeRTOS Tasks
  xTaskCreate(relayTask, "relay", 4096, nullptr, 5, nullptr);
  xTaskCreate(canTask, "can", 4096, nullptr, 3, nullptr);
}

// ====================== LOOP (BLE Handler) ======================
void loop() {
  // --- Saklar Bluetooth (pin 4) ---
  bool wantBle = (digitalRead(PIN_BLE_SW) == BLE_SW_ON);
  if (wantBle != bleEnabled) {
    delay(30); // debounce
    if ((digitalRead(PIN_BLE_SW) == BLE_SW_ON) == wantBle) {
      bleEnabled = wantBle;
      Serial.println(bleEnabled ? "Bluetooth ON" : "Bluetooth OFF");
      if (!bleEnabled && client && client->isConnected()) client->disconnect();
    }
  }
  if (!bleEnabled) {
    chr = nullptr;
    delay(100);
    return;   // Relay precharge & CAN tetap jalan di task masing-masing
  }

  if (!client || !client->isConnected() || !chr) {
    chr = nullptr;
    Serial.println("Menghubungkan BLE BMS...");
    if (!connectBms()) { 
      delay(3000); 
      return; 
    }
    Serial.println("BLE BMS Terhubung!");
  }
  
  // Minta data BMS tiap 1 detik
  static uint32_t lastReq = 0;
  if (chr && millis() - lastReq >= 1000) {
    lastReq = millis();
    chr->writeValue(REQ_NEW, sizeof(REQ_NEW), false);
  }

  delay(50);
}