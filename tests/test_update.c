// Compile the production HTTP handler and boot policy against scripted IDF calls.
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "ota_update.h"

enum fault { NONE, NO_SLOT, BEGIN_FAIL, BAD_MAGIC, EOF_BODY, RX_TIMEOUT, WRITE_FAIL,
             END_FAIL, DESC_FAIL, WRONG_PROJECT, SELECT_FAIL };
static enum fault failure;
static esp_partition_t slot = {.subtype=16, .size=2051};
static const esp_app_desc_t project = {.project_name="ota_lab"};
static uint8_t image[2051], flash[2051];
static size_t offset, written, max_chunk;
static httpd_req_t req;
static unsigned begins, aborts, ends, descriptions, selects, reboots;
static bool open_handle, selected, acknowledged;
static const char *status;
static const int handle = 42;

const esp_partition_t *esp_ota_get_next_update_partition(const esp_partition_t *p)
{
    assert(!p);
    return failure == NO_SLOT ? NULL : &slot;
}
esp_err_t esp_ota_begin(const esp_partition_t *p, size_t n, esp_ota_handle_t *out)
{
    assert(p == &slot && n == req.content_len && !begins++);
    if (failure == BEGIN_FAIL) return -1;
    *out = handle;
    open_handle = true;
    return ESP_OK;
}
int httpd_req_recv(httpd_req_t *r, char *dst, size_t n)
{
    assert(r == &req && open_handle && n && n <= 1024 && n <= r->content_len-offset);
    if (offset && failure == EOF_BODY) return 0;
    if (offset && failure == RX_TIMEOUT) return -1;
    if (n > max_chunk) n = max_chunk;
    memcpy(dst, image+offset, n);
    offset += n;
    return (int)n;
}
esp_err_t esp_ota_write(esp_ota_handle_t h, const void *data, size_t n)
{
    assert(h == handle && open_handle && written+n <= sizeof(flash));
    if (failure == WRITE_FAIL && written) return -1;
    memcpy(flash+written, data, n);
    written += n;
    return ESP_OK;
}
esp_err_t esp_ota_abort(esp_ota_handle_t h)
{
    assert(h == handle && open_handle && !ends && !aborts++);
    open_handle = false;
    return ESP_OK;
}
esp_err_t esp_ota_end(esp_ota_handle_t h)
{
    assert(h == handle && open_handle && !ends++ && !aborts);
    assert(written == req.content_len && !memcmp(flash, image, written));
    open_handle = false;
    return failure == END_FAIL ? -1 : ESP_OK;
}
esp_err_t esp_ota_get_partition_description(const esp_partition_t *p, esp_app_desc_t *out)
{
    assert(p == &slot && ends == 1 && !descriptions++);
    *out = project;
    if (failure == WRONG_PROJECT) strcpy(out->project_name, "other");
    return failure == DESC_FAIL ? -1 : ESP_OK;
}
const esp_app_desc_t *esp_app_get_description(void) { return &project; }
esp_err_t esp_ota_set_boot_partition(const esp_partition_t *p)
{
    assert(p == &slot && descriptions == 1 && !selects++);
    if (failure == SELECT_FAIL) return -1;
    selected = true;
    return ESP_OK;
}
esp_err_t httpd_resp_set_status(httpd_req_t *r, const char *code)
{
    assert(r == &req && !status);
    status = code;
    return ESP_OK;
}
esp_err_t httpd_resp_set_type(httpd_req_t *r, const char *type)
{
    assert(r == &req && !strcmp(type,"text/plain"));
    return ESP_OK;
}
esp_err_t httpd_resp_sendstr(httpd_req_t *r, const char *msg)
{
    assert(r == &req && msg[0] && status && !open_handle);
    acknowledged = true;
    return ESP_OK;
}
void vTaskDelay(unsigned ticks) { assert(acknowledged && ticks > 0); }
void esp_restart(void) { assert(acknowledged && selected && !open_handle); reboots++; }

static void upload_case(enum fault fault, size_t len, size_t chunk, const char *want)
{
    req.content_len = len;
    max_chunk = chunk;
    offset = written = begins = ends = aborts = descriptions = selects = reboots = 0;
    selected = open_handle = acknowledged = false;
    status = NULL;
    failure = fault;
    image[0] = fault == BAD_MAGIC ? 0 : 0xe9;
    assert(upload(&req) == ESP_OK); // HTTP error replies are delivered successfully.
    assert(status && !strcmp(status,want) && acknowledged && !open_handle);
    bool ok = want[0] == '2';
    bool start = len && len <= slot.size && fault != NO_SLOT;
    bool aborted = fault == BAD_MAGIC || fault == EOF_BODY || fault == RX_TIMEOUT || fault == WRITE_FAIL;
    assert(begins == (unsigned)start && aborts == (unsigned)aborted);
    assert(ends == (unsigned)(start && !aborted && fault != BEGIN_FAIL));
    assert(descriptions == (unsigned)(ends && fault != END_FAIL));
    assert(selects == (unsigned)(ok || fault == SELECT_FAIL));
    assert(selected == ok && reboots == (unsigned)ok);
    if (fault == BAD_MAGIC) assert(written == 0);
}

static esp_ota_img_states_t trial_state;
static int get_result, action_result;
static unsigned queried, confirmed, rolled_back;

esp_err_t esp_ota_get_state_partition(const esp_partition_t *p, esp_ota_img_states_t *s)
{
    assert(p == &slot);
    queried++;
    *s = trial_state;
    return get_result;
}
esp_err_t esp_ota_mark_app_valid_cancel_rollback(void) { confirmed++; return action_result; }
esp_err_t esp_ota_mark_app_invalid_rollback_and_reboot(void) { rolled_back++; return action_result; }

static void test_boot(void)
{
    esp_partition_t factory = {.subtype=ESP_PARTITION_SUBTYPE_APP_FACTORY};
    assert(verify_boot(&factory,"1.0.0") == ESP_OK && queried == 0);
    trial_state = ESP_OTA_IMG_VALID;
    assert(verify_boot(&slot,"2.0.0-candidate") == ESP_OK && queried == 1);
    trial_state = ESP_OTA_IMG_PENDING_VERIFY;
    get_result = -11;
    assert(verify_boot(&slot,"2.0.0-candidate") == -11 && !confirmed && !rolled_back);
    get_result = ESP_OK;
    assert(verify_boot(&slot,"2.0.0-candidate") == ESP_OK && confirmed == 1 && !rolled_back);
    action_result = -12;
    assert(verify_boot(&slot,"2.0.0-candidate") == -12 && confirmed == 2);
    assert(verify_boot(&slot,"2.0.0-faulty") == -12 && rolled_back == 1 && confirmed == 2);
    action_result = ESP_OK;
    assert(verify_boot(&slot,"2.0.0-faulty") == ESP_OK && rolled_back == 2 && confirmed == 2);
}

int main(void)
{
    for (size_t i=1; i<sizeof(image); i++) image[i]=(uint8_t)(i*37);
    const char *bad = "400 Bad Request";
    upload_case(NONE, 0, 17, bad);
    upload_case(NONE, slot.size+1, 17, bad);
    upload_case(NO_SLOT, 100, 17, bad);
    upload_case(BEGIN_FAIL, 100, 17, "503 Service Unavailable");
    const enum fault failures[] = {BAD_MAGIC, EOF_BODY, RX_TIMEOUT, WRITE_FAIL, END_FAIL, DESC_FAIL, WRONG_PROJECT};
    for (size_t i=0; i<sizeof(failures)/sizeof(failures[0]); i++)
        upload_case(failures[i], slot.size, 17, bad);
    upload_case(SELECT_FAIL, slot.size, 17, "500 Internal Server Error");
    const size_t chunks[] = {1, 17, 1023, 1024, 1025};
    for (size_t i=0; i<sizeof(chunks)/sizeof(chunks[0]); i++)
        upload_case(NONE, slot.size, chunks[i], "200 OK");
    test_boot();
    puts("PASS: upload lifecycle, streamed bytes, failure cleanup, slot selection and trial boot decisions");
}
