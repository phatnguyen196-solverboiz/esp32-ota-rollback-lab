#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include "bootloader_random.h"
#include "esp_app_desc.h"
#include "ota_update.h"
#include "esp_log.h"
#include "nvs.h"
#include "esp_check.h"
#include "esp_event.h"
#include "esp_http_server.h"
#include "esp_netif.h"
#include "esp_ota_ops.h"
#include "esp_random.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"

static const char *TAG = "ota_lab";

static esp_err_t show_status(httpd_req_t *req)
{
    char json[192];
    snprintf(json, sizeof(json),
             "{\"version\":\"%s\",\"slot\":\"%s\",\"uptime_ms\":%" PRId64 "}\n",
             esp_app_get_description()->version, esp_ota_get_running_partition()->label,
             esp_timer_get_time() / 1000);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, json);
}

static void start_access_point(void)
{
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_t *iface = esp_netif_create_default_wifi_ap();
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_AP));
    wifi_config_t ap = {.ap = {.ssid = "ESP32-OTA-Lab", .authmode = WIFI_AUTH_WPA2_PSK,
                               .channel = 1, .max_connection = 1}};
    // Keep one per-device lab key across reboots so the client can reconnect.
    nvs_handle_t store;
    ESP_ERROR_CHECK(nvs_open("ota_lab", NVS_READWRITE, &store));
    size_t capacity = sizeof(ap.ap.password);
    esp_err_t err = nvs_get_str(store, "ap_key", (char *)ap.ap.password, &capacity);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        // Wi-Fi is still off. Enable the bootloader entropy source temporarily.
        bootloader_random_enable();
        uint32_t words[2];
        esp_fill_random(words, sizeof(words));
        bootloader_random_disable();
        snprintf((char *)ap.ap.password, sizeof(ap.ap.password), "%08" PRIx32 "%08" PRIx32,
                 words[0], words[1]);
        ESP_ERROR_CHECK(nvs_set_str(store, "ap_key", (char *)ap.ap.password));
        ESP_ERROR_CHECK(nvs_commit(store));
    } else {
        ESP_ERROR_CHECK(err);
    }
    nvs_close(store);
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &ap));
    ESP_ERROR_CHECK(esp_wifi_start());
    esp_netif_ip_info_t ip;
    ESP_ERROR_CHECK(esp_netif_get_ip_info(iface, &ip));
    printf("Lab AP: %s | password: %s | http://" IPSTR "\n", ap.ap.ssid, ap.ap.password,
           IP2STR(&ip.ip));
}

void app_main(void)
{
    ESP_ERROR_CHECK(nvs_flash_init());
    const esp_partition_t *running = esp_ota_get_running_partition();
    const char *version = esp_app_get_description()->version;
    ESP_LOGI(TAG, "Boot version=%s slot=%s", version, running->label);
    start_access_point();

    httpd_handle_t server;
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.stack_size = 6144;
    ESP_ERROR_CHECK(httpd_start(&server, &config));
    const httpd_uri_t status = {.uri = "/status", .method = HTTP_GET, .handler = show_status};
    const httpd_uri_t update = {.uri = "/update", .method = HTTP_POST, .handler = upload};
    ESP_ERROR_CHECK(httpd_register_uri_handler(server, &status));

    ESP_ERROR_CHECK(verify_boot(running, version));
    ESP_ERROR_CHECK(httpd_register_uri_handler(server, &update));
    for (;;) {
        ESP_LOGI(TAG, "heartbeat version=%s slot=%s uptime_ms=%" PRId64,
                 version, running->label, esp_timer_get_time() / 1000);
        vTaskDelay(pdMS_TO_TICKS(2000));
    }
}
