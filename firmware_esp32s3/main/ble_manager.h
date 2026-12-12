#pragma once
#include <stdbool.h>

// Dual BLE Central (NimBLE native): JK BMS + Fardriver
void ble_manager_init(void);                 // panggil sekali setelah nvs_flash_init()
void ble_manager_set_enabled(bool enabled);  // dari saklar fisik GPIO4
void ble_manager_poll(void);                 // panggil periodik (~10-100 ms) dari Core 1
