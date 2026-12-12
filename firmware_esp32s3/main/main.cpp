// ============================================================================
//  EV Telemetry ESP32-S3  -  Core 1: BLE + sensor + CAN + saklar | Core 0: WiFi + MQTT
// ============================================================================
#include "driver/gpio.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"

#include "app_config.h"
#include "ble_manager.h"
#include "mqtt_cloud.h"
#include "sensor_can.h"
#include "shared_data.h"

SharedData   g_data;
portMUX_TYPE g_mux = portMUX_INITIALIZER_UNLOCKED;

static const char *TAG = "MAIN";

// Core 1: polling cepat + (opsional) debounce saklar BLE
static void core1_task(void *)
{
#if USE_BLE_SWITCH
    bool stable = (gpio_get_level(PIN_BLE_SW) == 0);
    bool last_raw = stable;
    uint32_t t_change = 0;

    ble_manager_set_enabled(stable);
    portENTER_CRITICAL(&g_mux); g_data.ble_sw_on = stable; portEXIT_CRITICAL(&g_mux);
#else
    ESP_LOGI(TAG, "BLE selalu ON (saklar GPIO4 dinonaktifkan)");
    ble_manager_set_enabled(true);
    portENTER_CRITICAL(&g_mux); g_data.ble_sw_on = true; portEXIT_CRITICAL(&g_mux);
#endif

    for (;;) {
#if USE_BLE_SWITCH
        uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);

        bool raw = (gpio_get_level(PIN_BLE_SW) == 0);
        if (raw != last_raw) { last_raw = raw; t_change = now; }
        if (raw != stable && now - t_change >= 30) {          // debounce 30 ms
            stable = raw;
            ESP_LOGI(TAG, "%s", stable ? "BLE ON" : "BLE OFF (mode tuning via HP)");
            ble_manager_set_enabled(stable);
            portENTER_CRITICAL(&g_mux); g_data.ble_sw_on = stable; portEXIT_CRITICAL(&g_mux);
        }
#endif

        sensor_can_poll();
        ble_manager_poll();
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

extern "C" void app_main(void)
{
    esp_err_t r = nvs_flash_init();
    if (r == ESP_ERR_NVS_NO_FREE_PAGES || r == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        r = nvs_flash_init();
    }
    ESP_ERROR_CHECK(r);
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());

#if USE_BLE_SWITCH
    gpio_config_t io = {};
    io.pin_bit_mask = 1ULL << PIN_BLE_SW;
    io.mode = GPIO_MODE_INPUT;
    io.pull_up_en = GPIO_PULLUP_ENABLE;
    gpio_config(&io);
#endif

    sensor_can_init();
    ble_manager_init();

    xTaskCreatePinnedToCore(core1_task, "core1", 6144, nullptr, 5, nullptr, 1);   // Core 1
    mqtt_cloud_start();                                                            // Core 0
}
