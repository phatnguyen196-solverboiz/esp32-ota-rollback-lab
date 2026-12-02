#include <string.h>
#include "ota_update.h"
#include "esp_app_desc.h"
#include "esp_app_format.h"
#include "esp_log.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static esp_err_t respond(httpd_req_t *req, const char *status, const char *message)
{
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "text/plain");
    return httpd_resp_sendstr(req, message);
}

esp_err_t upload(httpd_req_t *req)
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

esp_err_t verify_boot(const esp_partition_t *running, const char *version)
{
    if (running->subtype == ESP_PARTITION_SUBTYPE_APP_FACTORY) return ESP_OK;
    esp_ota_img_states_t state;
    esp_err_t err = esp_ota_get_state_partition(running, &state);
    if (err != ESP_OK || state != ESP_OTA_IMG_PENDING_VERIFY) return err;
    if (strcmp(version, "2.0.0-faulty") == 0) {
        ESP_LOGW("ota_lab", "Injected self-test failure; requesting rollback");
        return esp_ota_mark_app_invalid_rollback_and_reboot();
    }
    err = esp_ota_mark_app_valid_cancel_rollback();
    if (err == ESP_OK) ESP_LOGI("ota_lab", "Self-test passed; image confirmed");
    return err;
}
