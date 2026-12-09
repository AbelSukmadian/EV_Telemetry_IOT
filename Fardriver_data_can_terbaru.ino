/****************************************************************************
 * ESP32 & Fardriver BLE Controller + CAN TX to Master
 ****************************************************************************/

#include <Arduino.h>
#include <BLEDevice.h>
#include <BLEUtils.h>
#include <BLEScan.h>
#include <BLEAdvertisedDevice.h>
#include "driver/twai.h"

// --- Konfigurasi CAN (Sesuaikan Pin) ---
#define PIN_CAN_TX 5
#define PIN_CAN_RX 6
#define CAN_INTERVAL 100 // Kirim data CAN setiap 100ms
#define PIN_BLE_SW 8     // saklar ke GND: ON (tersambung GND) = Bluetooth aktif
#define BLE_SW_ON LOW    // ganti ke HIGH jika logikanya mau dibalik

// --- BLE Configuration ---
#define SERVICE_UUID        "0000ffe0-0000-1000-8000-00805f9b34fb"
#define CHARACTERISTIC_UUID "0000ffec-0000-1000-8000-00805f9b34fb"

// Struktur Data Fardriver
struct FardriverData {
  float voltage = 0;
  float lineCurrent = 0;
  float power = 0;
  float rpm = 0;
  int16_t rawRpm = 0;
  
  // Status Laju
  int gear = 1;              // 1, 2, 3
  bool isReverse = false;    // Mundur
  bool isParking = false;    // Parking (P)
  
  float speed = 0;
  int controllerTemp = 0;
  int motorTemp = 0;
  int soc = 0;
  bool isRegenFromCurrent = false; 
};

FardriverData controllerData;
static BLEAdvertisedDevice* myDevice = nullptr;
static BLEClient* pClient = nullptr;
static BLERemoteCharacteristic* pRemoteCharacteristic = nullptr;
static bool connected = false;
static bool needsToScan = false;
static bool bleEnabled = true;   // status Bluetooth dari saklar

unsigned long lastPacketTime = 0;
unsigned long lastPrintTime = 0;
unsigned long lastCanTime = 0;
const unsigned long printInterval = 500; 

const uint8_t flash_read_addr[55] = {
  0xE2, 0xE8, 0xEE, 0xE4, 0x06, 0x0C, 0x12, 0xE2, 0xE8, 0xEE, 0x18, 0x1E, 0x24, 0x2A,
  0xE2, 0xE8, 0xEE, 0x30, 0x5D, 0x63, 0x69, 0xE2, 0xE8, 0xEE, 0x7C, 0x82, 0x88, 0x8E,
  0xE2, 0xE8, 0xEE, 0x94, 0x9A, 0xA0, 0xA6, 0xE2, 0xE8, 0xEE, 0xAC, 0xB2, 0xB8, 0xBE,
  0xE2, 0xE8, 0xEE, 0xC4, 0xCA, 0xD0, 0xE2, 0xE8, 0xEE, 0xD6, 0xDC, 0xF4, 0xFA
};

// Prototipe Fungsi
void processPacket(uint8_t* pData, size_t length);
bool verifyCRC(uint8_t* data, uint16_t length);
bool connectToServer();
void startScan();
void printControllerData();
void sendFardriverCAN();

// --- BLE CALLBACKS ---
static void notifyCallback(BLERemoteCharacteristic* pBLERemoteCharacteristic, uint8_t* pData, size_t length, bool isNotify) {
  processPacket(pData, length);
}

class MyClientCallback : public BLEClientCallbacks {
  void onConnect(BLEClient* pclient_cb) {
    connected = true;
    needsToScan = false;
  }
  void onDisconnect(BLEClient* pclient_cb) {
    connected = false;
    if (myDevice != nullptr) {
        delete myDevice;
        myDevice = nullptr;
    }
    needsToScan = bleEnabled;   // jangan scan ulang kalau Bluetooth dimatikan
  }
};

class MyAdvertisedDeviceCallbacks : public BLEAdvertisedDeviceCallbacks {
  void onResult(BLEAdvertisedDevice advertisedDevice) {
    if (advertisedDevice.haveServiceUUID() && advertisedDevice.isAdvertisingService(BLEUUID(SERVICE_UUID))) {
      if (myDevice == nullptr) {
        myDevice = new BLEAdvertisedDevice(advertisedDevice);
        BLEDevice::getScan()->stop();
        needsToScan = false;
      }
    }
  }
};

// --- DATA PROCESSING & VALIDATION ---
void processPacket(uint8_t* packet, size_t length) {
  if (!verifyCRC(packet, length)) return;
  uint8_t id = packet[1] & 0x3F;
  if (id >= sizeof(flash_read_addr)) return;
  uint8_t address = flash_read_addr[id];
  uint8_t* pData = &packet[2];
  
  switch (address) {
    case 0xE2:
      // Ekstraksi Status: Bit 2-3 untuk Gear, Bit 4 untuk Reverse, Bit 5 untuk Parking
      // (Catatan: Masking bit ini adalah standar umum Fardriver, bisa sedikit berbeda tiap versi firmware)
      controllerData.gear = ((pData[0] >> 2) & 0b11) + 1;
      controllerData.isReverse = false; 
      controllerData.isParking = false; 
      //controllerData.isReverse = (pData[0] & (1 << 4)) != 0; 
      //controllerData.isParking = (pData[0] & (1 << 5)) != 0; 
      
      controllerData.rawRpm = (int16_t)((pData[7] << 8) | pData[6]);
      static uint8_t lastE2[2];
      if (memcmp(lastE2, pData, 2) != 0) {
        memcpy(lastE2, pData, 2);
        Serial.printf("E2: byte0=%02X byte1=%02X\n", pData[0], pData[1]);
      }
      break;
      
    case 0xE8: {
      float new_voltage = ((pData[1] << 8) | pData[0]) / 10.0f;
      if (new_voltage >= 0 && new_voltage <= 100.0f) { controllerData.voltage = new_voltage; }
      
      float new_lineCurrent = (int16_t)((pData[5] << 8) | pData[4]) / 4.0f;
      if (new_lineCurrent >= -100.0f && new_lineCurrent <= 300.0f) { 
          controllerData.lineCurrent = new_lineCurrent; 
      }
      controllerData.isRegenFromCurrent = (controllerData.lineCurrent < 0);
      break;
    }
    case 0xD6: {
      int new_controllerTemp = (int16_t)((pData[11] << 8) | pData[10]);
      if (new_controllerTemp > -20 && new_controllerTemp < 100) { controllerData.controllerTemp = new_controllerTemp; }
      break;
    }
    case 0xF4: {
      int new_motorTemp = (int16_t)((pData[1] << 8) | pData[0]);
      if (new_motorTemp > -20 && new_motorTemp < 200) { controllerData.motorTemp = new_motorTemp; }
      controllerData.soc = pData[3];
      break;
    }
  }
  
  const float wheel_circumference_m = 1.416;
  const int motor_pole_pairs = 20;

  int16_t displayRawRpm = (controllerData.rawRpm < 0) ? 0 : controllerData.rawRpm;
  controllerData.rpm = displayRawRpm / motor_pole_pairs;
  controllerData.speed = (controllerData.rpm * wheel_circumference_m * 60.0) / 1000.0;
  
  if (controllerData.voltage > 0) {
    controllerData.power = controllerData.voltage * controllerData.lineCurrent;
  }
  
  lastPacketTime = millis();
}

bool verifyCRC(uint8_t* data, uint16_t length) {
  if (length != 16) return false;
  uint16_t crc = 0x7F3C;
  for (int i = 0; i < 14; i++) {
    crc ^= data[i];
    for (int j = 0; j < 8; j++) {
      crc = (crc & 1) ? (crc >> 1) ^ 0xA001 : crc >> 1;
    }
  }
  return crc == ((data[15] << 8) | data[14]);
}

// --- FUNGSI CAN TRANSMIT KEU MASTER ---
void sendFardriverCAN() {
  // FRAME 1: Data Kelistrikan & Status Berkendara (ID 0x300)
  twai_message_t msg1 = {};
  msg1.identifier = 0x300;
  msg1.data_length_code = 8;
  
  uint16_t v10 = (uint16_t)(controllerData.voltage * 10.0f);
  int16_t i10  = (int16_t)(controllerData.lineCurrent * 10.0f);
  int16_t rpm  = (int16_t)controllerData.rpm;
  uint8_t spd  = (uint8_t)controllerData.speed;
  
  // Status Byte: [Bit 5: Parking] [Bit 4: Reverse] [Bit 0-1: Gear 1-3]
  uint8_t driveStatus = (controllerData.gear & 0x03);
  if (controllerData.isReverse) driveStatus |= (1 << 4);
  if (controllerData.isParking) driveStatus |= (1 << 5);

  msg1.data[0] = v10 & 0xFF;  msg1.data[1] = v10 >> 8;
  msg1.data[2] = i10 & 0xFF;  msg1.data[3] = i10 >> 8;
  msg1.data[4] = rpm & 0xFF;  msg1.data[5] = rpm >> 8;
  msg1.data[6] = spd;
  msg1.data[7] = driveStatus;
  twai_transmit(&msg1, pdMS_TO_TICKS(5));

  // FRAME 2: Suhu & SOC (ID 0x301)
  twai_message_t msg2 = {};
  msg2.identifier = 0x301;
  msg2.data_length_code = 3;
  
  msg2.data[0] = (uint8_t)controllerData.controllerTemp;
  msg2.data[1] = (uint8_t)controllerData.motorTemp;
  msg2.data[2] = (uint8_t)controllerData.soc;
  twai_transmit(&msg2, pdMS_TO_TICKS(5));
}

// --- BLE HELPER FUNCTIONS ---
void startScan() {
  if (myDevice != nullptr) {
    delete myDevice;
    myDevice = nullptr;
  }
  BLEDevice::getScan()->start(0, nullptr, false);
}

bool connectToServer() {
  if (!pClient->connect(myDevice)) return false;
  BLERemoteService* pRemoteService = pClient->getService(BLEUUID(SERVICE_UUID));
  if (!pRemoteService) { pClient->disconnect(); return false; }
  pRemoteCharacteristic = pRemoteService->getCharacteristic(BLEUUID(CHARACTERISTIC_UUID));
  if (!pRemoteCharacteristic) { pClient->disconnect(); return false; }
  
  if (pRemoteCharacteristic->canNotify()) {
    pRemoteCharacteristic->registerForNotify(notifyCallback);
  }
  return true;
}

// --- SERIAL OUTPUT ---
void printControllerData() {
  Serial.println("--- Fardriver Controller Data ---");
  Serial.print("Voltage: "); Serial.print(controllerData.voltage, 1); Serial.println(" V");
  Serial.print("Line Current: "); Serial.print(controllerData.lineCurrent, 1); Serial.println(" A");
  
  Serial.print("Status Laju: ");
  if (controllerData.isParking) Serial.println("PARKING (P)");
  else if (controllerData.isReverse) Serial.println("MUNDUR (R)");
  else { Serial.print("MAJU - GEAR "); Serial.println(controllerData.gear); }

  Serial.print("Speed: "); Serial.print(controllerData.speed, 1); Serial.println(" km/h");
  Serial.print("Controller Temp: "); Serial.print(controllerData.controllerTemp); Serial.println(" C");
  Serial.print("Motor Temp: "); Serial.print(controllerData.motorTemp); Serial.println(" C");
  Serial.print("SOC: "); Serial.print(controllerData.soc); Serial.println(" %");
  Serial.println("--------------------------------");
}

// --- SETUP ---
void setup(void) {
  Serial.begin(115200);
  Serial.println("Starting ESP32 Fardriver BLE Client...");

  // Inisialisasi CAN (TWAI) 500 kbps
  twai_general_config_t g_config = TWAI_GENERAL_CONFIG_DEFAULT((gpio_num_t)PIN_CAN_TX, (gpio_num_t)PIN_CAN_RX, TWAI_MODE_NORMAL);
  twai_timing_config_t t_config = TWAI_TIMING_CONFIG_500KBITS();
  twai_filter_config_t f_config = TWAI_FILTER_CONFIG_ACCEPT_ALL();
  
  if (twai_driver_install(&g_config, &t_config, &f_config) == ESP_OK && twai_start() == ESP_OK) {
    Serial.println("CAN TX Siap (500 kbps).");
  } else {
    Serial.println("CAN Gagal Inisialisasi!");
  }

  pinMode(PIN_BLE_SW, INPUT_PULLUP);
  bleEnabled = (digitalRead(PIN_BLE_SW) == BLE_SW_ON);

  BLEDevice::init("ESP32 Fardriver Client");
  pClient = BLEDevice::createClient();
  pClient->setClientCallbacks(new MyClientCallback());
  BLEScan* pBLEScan = BLEDevice::getScan();
  pBLEScan->setAdvertisedDeviceCallbacks(new MyAdvertisedDeviceCallbacks());
  pBLEScan->setActiveScan(true);
  needsToScan = bleEnabled;
}

// --- MAIN LOOP ---
void loop(void) {
  // --- Saklar Bluetooth (pin 8) ---
  bool wantBle = (digitalRead(PIN_BLE_SW) == BLE_SW_ON);
  if (wantBle != bleEnabled) {
    delay(30); // debounce
    if ((digitalRead(PIN_BLE_SW) == BLE_SW_ON) == wantBle) {
      bleEnabled = wantBle;
      Serial.println(bleEnabled ? "Bluetooth ON" : "Bluetooth OFF");
      if (bleEnabled) {
        needsToScan = true;
      } else {
        needsToScan = false;
        BLEDevice::getScan()->stop();
        if (connected) pClient->disconnect();   // myDevice dibersihkan di onDisconnect
        else if (myDevice != nullptr) { delete myDevice; myDevice = nullptr; }
      }
    }
  }
  if (!bleEnabled) {
    delay(100);
    return;
  }

  if (needsToScan && !connected) {
    startScan();
    needsToScan = false;
  }

  if (myDevice != nullptr && !connected) {
    if (connectToServer()) {
      Serial.println("Connected to Fardriver Controller");
    } else {
      Serial.println("Failed to connect, retrying...");
      delete myDevice;
      myDevice = nullptr;
      needsToScan = true;
    }
  }
  
  if (connected) {
    unsigned long currentTime = millis();
    
    // Kirim CAN tiap 100ms untuk real-time logger/dashboard
    if (currentTime - lastCanTime > CAN_INTERVAL) {
      sendFardriverCAN();
      lastCanTime = currentTime;
    }

    // Print Serial tiap 500ms
    if (currentTime - lastPrintTime > printInterval) {
      printControllerData();
      lastPrintTime = currentTime;
    }
  } else {
    delay(2000); 
  }
  
  delay(10);
}