#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include "bootloader_random.h"
#include "esp_app_desc.h"
#include "esp_app_format.h"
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

static esp_err_t respond(httpd_req_t *req, const char *status, const char *message)
{
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "text/plain");
    return httpd_resp_sendstr(req, message);
}

static esp_err_t upload(httpd_req_t *req)
{
    const esp_partition_t *next = esp_ota_get_next_update_partition(NULL);
    if (!next || req->content_len == 0 || req->content_len > next->size)
        return respond(req, "400 Bad Request", "Send a raw ota_lab.bin that fits the slot.\n");
    esp_ota_handle_t handle;
    if (esp_ota_begin(next, req->content_len, &handle) != ESP_OK)
        return respond(req, "503 Service Unavailable", "Inactive slot unavailable.\n");

    uint8_t block[1024];
    size_t remaining = req->content_len;
    bool first = true;
    while (remaining) {
        int count = httpd_req_recv(req, (char *)block,
                                  remaining < sizeof(block) ? remaining : sizeof(block));
        if (count <= 0 || (first && block[0] != ESP_IMAGE_HEADER_MAGIC) ||
            esp_ota_write(handle, block, count) != ESP_OK) {
            esp_ota_abort(handle);
            return respond(req, "400 Bad Request", "Incomplete upload or invalid image.\n");
        }
        first = false;
        remaining -= count;
    }
    // esp_ota_end consumes the handle even when verification fails.
    esp_app_desc_t candidate;
    if (esp_ota_end(handle) != ESP_OK ||
        esp_ota_get_partition_description(next, &candidate) != ESP_OK ||
        strncmp(candidate.project_name, esp_app_get_description()->project_name,
                sizeof(candidate.project_name)) != 0)
        return respond(req, "400 Bad Request", "Image verification or project check failed.\n");
    if (esp_ota_set_boot_partition(next) != ESP_OK)
        return respond(req, "500 Internal Server Error", "Could not select the new slot.\n");

    respond(req, "200 OK", "Image accepted. Restarting for the boot self-test.\n");
    vTaskDelay(pdMS_TO_TICKS(300));
    esp_restart();
    return ESP_OK;
}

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

    esp_ota_img_states_t state;
    if (running->subtype != ESP_PARTITION_SUBTYPE_APP_FACTORY) {
        ESP_ERROR_CHECK(esp_ota_get_state_partition(running, &state));
        if (state == ESP_OTA_IMG_PENDING_VERIFY) {
            // Storage, AP and HTTP have initialized. Fault injection tests rollback.
            if (strcmp(version, "2.0.0-faulty") == 0) {
                ESP_LOGW(TAG, "Injected self-test failure; requesting rollback");
                ESP_ERROR_CHECK(esp_ota_mark_app_invalid_rollback_and_reboot());
            }
            ESP_ERROR_CHECK(esp_ota_mark_app_valid_cancel_rollback());
            ESP_LOGI(TAG, "Self-test passed; image confirmed");
        }
    }
    ESP_ERROR_CHECK(httpd_register_uri_handler(server, &update));
    for (;;) {
        ESP_LOGI(TAG, "heartbeat version=%s slot=%s uptime_ms=%" PRId64,
                 version, running->label, esp_timer_get_time() / 1000);
        vTaskDelay(pdMS_TO_TICKS(2000));
    }
}
