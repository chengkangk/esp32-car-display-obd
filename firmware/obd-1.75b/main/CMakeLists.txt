idf_component_register(
    SRCS "main.cpp" "runtime.cpp" "network.cpp" "elm327.cpp" "ui.cpp" "material.cpp" "sd_install.cpp" "display_port.cpp"
    INCLUDE_DIRS "."
    REQUIRES ObdCore esp_driver_usb_serial_jtag mbedtls nvs_flash esp_wifi esp_event esp_netif esp_http_server esp_timer lwip espressif__esp_new_jpeg
    EMBED_TXTFILES "web/index.html" "web/app.mjs" "web/input.mjs")
target_compile_features(${COMPONENT_LIB} PRIVATE cxx_std_17)
target_compile_options(${COMPONENT_LIB} PRIVATE -Wno-missing-field-initializers)
foreach(icon engine rpm speed coolant up down)
    target_add_binary_data(${COMPONENT_LIB} "${CMAKE_CURRENT_SOURCE_DIR}/icons/${icon}.bgra" BINARY RENAME_TO obd_${icon})
endforeach()
