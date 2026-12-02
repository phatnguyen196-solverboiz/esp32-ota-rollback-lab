idf_component_register(SRCS "ota_lab.c" INCLUDE_DIRS "." REQUIRES app_update bootloader_support esp_app_format esp_event esp_http_server esp_netif esp_system esp_timer esp_wifi nvs_flash)
