#pragma once
#include "esp_http_server.h"
#include "esp_ota_ops.h"

esp_err_t upload(httpd_req_t *req);
esp_err_t verify_boot(const esp_partition_t *running, const char *version);
