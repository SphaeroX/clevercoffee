idf_component_register(
    SRCS
        "main.cpp" "outputs.cpp" "switches.cpp" "sensor.cpp" "sensor_tsic.cpp" "sensor_ds18b20.cpp" "control.cpp"
        "history.cpp" "shot_log.cpp" "store.cpp" "legacy_file.cpp" "auth.cpp" "system.cpp" "wifi.cpp" "ota.cpp"
        "web_server.cpp" "display.cpp"
        "logic/config_json.cpp" "logic/legacy_import.cpp" "logic/own_host.cpp" "logic/sensor_codec.cpp" "logic/state_json.cpp"
    INCLUDE_DIRS "."
    PRIV_REQUIRES
        core scale
        app_update bootloader_support esp_app_format esp_driver_gpio esp_driver_i2c esp_driver_rmt esp_event
        esp_http_server esp_netif esp_system esp_timer esp_wifi mbedtls nvs_flash)
target_compile_features(${COMPONENT_LIB} PRIVATE cxx_std_20)
target_compile_options(${COMPONENT_LIB} PRIVATE -Wall -Wextra -Wno-missing-field-initializers)
target_link_options(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=esp_panic_handler")
