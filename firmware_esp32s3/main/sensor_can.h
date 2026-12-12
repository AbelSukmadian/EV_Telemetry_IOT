#pragma once
// GPS GY-NEO6MV2 (UART1), Gyro SEN0386 (UART2), dan DS18B20 (1-Wire).
void sensor_can_init(void);
void sensor_can_poll(void);   // panggil tiap ~10 ms dari Core 1
