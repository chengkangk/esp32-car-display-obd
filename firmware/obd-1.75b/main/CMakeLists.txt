idf_component_register(
    SRCS "main.cpp" "runtime.cpp" "network.cpp" "elm327.cpp" "ui.cpp" "material.cpp" "display_port.cpp"
    INCLUDE_DIRS "."
    REQUIRES ObdCore nvs_flash esp_wifi esp_event esp_netif esp_http_server esp_timer lwip espressif__esp_new_jpeg
    EMBED_TXTFILES "web/index.html" "web/app.mjs" "web/input.mjs")
target_compile_features(${COMPONENT_LIB} PRIVATE cxx_std_17)
target_compile_options(${COMPONENT_LIB} PRIVATE -Wno-missing-field-initializers)
if(OBD_MATERIAL_FILE)
    if(NOT EXISTS "${OBD_MATERIAL_FILE}")
        message(FATAL_ERROR "OBD material pack does not exist: ${OBD_MATERIAL_FILE}")
    endif()
    target_add_binary_data(${COMPONENT_LIB} "${OBD_MATERIAL_FILE}" BINARY RENAME_TO obd_material)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE OBD_EMBEDDED_MATERIAL=1)
else()
    target_compile_definitions(${COMPONENT_LIB} PRIVATE OBD_EMBEDDED_MATERIAL=0)
endif()
