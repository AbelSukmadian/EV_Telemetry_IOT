idf_component_register(
    SRCS "main.cpp" "ble_manager.cpp" "sensor_can.cpp" "mqtt_cloud.cpp"
    INCLUDE_DIRS "."
    PRIV_REQUIRES esp_driver_gpio esp_driver_uart bt nvs_flash
                  esp_wifi esp_netif esp_event mqtt esp_timer
)
