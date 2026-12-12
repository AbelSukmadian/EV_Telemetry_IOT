#pragma once
// Data bersama antar-core. Semua akses WAJIB lewat g_mux (portMUX_TYPE).
#include <stdint.h>
#include "freertos/FreeRTOS.h"

struct SharedData {
    // Fardriver
    float   fd_volt = 0, fd_cur = 0, fd_power = 0, fd_speed = 0;
    int     fd_rpm = 0, gear = 1, ctrl_temp = 0, mot_temp = 0, fd_soc = 0;
    bool    is_reverse = false, is_parking = false;

    // JK BMS
    float    bms_volt = 0, bms_cur = 0, bms_t_mosfet = 0, bms_t1 = 0, bms_t2 = 0;
    float    bms_rem_ah = 0, bms_cap_ah = 0, bms_bal_cur = 0;
    int      bms_soc = 0;
    bool     bms_chg_on = false, bms_dsg_on = false, bms_bal_on = false;
    uint8_t  cell_count = 0;
    uint16_t cells[24] = {0};
    uint16_t cell_min = 0, cell_max = 0, cell_delta = 0;

    // Sensor eksternal: GPS GY-NEO6MV2, Gyro SEN0386 & DS18B20
    float    ds_temp = 0;
    float    gps_spd = 0, gps_lat = 0, gps_lon = 0, gps_alt = 0;
    uint8_t  gps_sats = 0;
    bool     gps_fix = false;

    float    acc_x = 0, acc_y = 0, acc_z = 0;
    float    gyro_x = 0, gyro_y = 0, gyro_z = 0;
    float    roll = 0, pitch = 0, yaw = 0, imu_temp = 0;

    // Waktu update terakhir (ms sejak boot, 0 = belum pernah)
    uint32_t t_jk = 0, t_fd = 0, t_gps = 0, t_imu = 0, t_ds = 0;

    bool    ble_sw_on = false;
};

extern SharedData   g_data;
extern portMUX_TYPE g_mux;

static inline void data_snapshot(SharedData *out)
{
    portENTER_CRITICAL(&g_mux);
    *out = g_data;
    portEXIT_CRITICAL(&g_mux);
}
