// SPDX-License-Identifier: Apache-2.0
#include "app_net.h"

#include <string.h>
#include <time.h>

#include "esp_check.h"
#include "esp_crt_bundle.h"
#include "esp_timer.h"
#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "mbedtls/platform_util.h"

static const char *TAG = "app_net";

#define CONNECTED_BIT BIT0
#define READ_CHUNK 4096
#define BUF_START (64 * 1024)
#define HTTP_TIMEOUT_MS 10000
#define RECONNECT_DELAY_MS 2000
/* 2020-01-01: any earlier clock means SNTP has not run yet. */
#define TIME_VALID_AFTER 1577836800

/* Single owner: the networking state lives here for the life of the app. */
static struct {
    EventGroupHandle_t events;
    esp_timer_handle_t retry;
} s_net;

static void retry_connect(void *arg)
{
    (void)arg;
    esp_wifi_connect();
}

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        xEventGroupClearBits(s_net.events, CONNECTED_BIT);
        ESP_LOGW(TAG, "Disconnected; retrying in %d ms", RECONNECT_DELAY_MS);
        /* Never block the event loop: reconnect from a one-shot timer. */
        esp_timer_stop(s_net.retry);
        esp_timer_start_once(s_net.retry, RECONNECT_DELAY_MS * 1000ULL);
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *ev = (const ip_event_got_ip_t *)data;
        ESP_LOGI(TAG, "Got IP " IPSTR, IP2STR(&ev->ip_info.ip));
        xEventGroupSetBits(s_net.events, CONNECTED_BIT);
    }
}

static esp_err_t ok_or_already(esp_err_t err)
{
    return err == ESP_ERR_INVALID_STATE ? ESP_OK : err;
}

esp_err_t app_net_start(const char *ssid, const char *password)
{
    if (!ssid || !password || s_net.events) {
        return ESP_ERR_INVALID_ARG;
    }
    s_net.events = xEventGroupCreate();
    if (!s_net.events) {
        return ESP_ERR_NO_MEM;
    }
    const esp_timer_create_args_t targs = {.callback = retry_connect, .name = "wifi_retry"};
    ESP_RETURN_ON_ERROR(esp_timer_create(&targs, &s_net.retry), TAG, "retry timer");
    ESP_RETURN_ON_ERROR(ok_or_already(esp_netif_init()), TAG, "netif");
    ESP_RETURN_ON_ERROR(ok_or_already(esp_event_loop_create_default()), TAG, "event loop");
    if (!esp_netif_create_default_wifi_sta()) {
        return ESP_FAIL;
    }
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_RETURN_ON_ERROR(esp_wifi_init(&cfg), TAG, "wifi init");
    ESP_RETURN_ON_ERROR(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL),
                        TAG, "wifi events");
    ESP_RETURN_ON_ERROR(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL),
                        TAG, "ip events");
    /* Credentials come from Vibe Mode's shared store: never persist a copy. */
    ESP_RETURN_ON_ERROR(esp_wifi_set_storage(WIFI_STORAGE_RAM), TAG, "storage");

    wifi_config_t wc = {0};
    strlcpy((char *)wc.sta.ssid, ssid, sizeof(wc.sta.ssid));
    strlcpy((char *)wc.sta.password, password, sizeof(wc.sta.password));
    wc.sta.threshold.authmode = password[0] ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    ESP_RETURN_ON_ERROR(esp_wifi_set_mode(WIFI_MODE_STA), TAG, "mode");
    esp_err_t err = esp_wifi_set_config(WIFI_IF_STA, &wc);
    mbedtls_platform_zeroize(&wc, sizeof(wc));
    ESP_RETURN_ON_ERROR(err, TAG, "config");
    ESP_RETURN_ON_ERROR(esp_wifi_start(), TAG, "start");
    /* Always-on display: keep the radio awake for prompt score updates. */
    esp_wifi_set_ps(WIFI_PS_NONE);

    /* UTC is enough: the clock only schedules polls around kickoff times. */
    esp_sntp_config_t sntp = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
    ESP_RETURN_ON_ERROR(esp_netif_sntp_init(&sntp), TAG, "sntp");
    ESP_LOGI(TAG, "Connecting to Wi-Fi");
    return ESP_OK;
}

bool app_net_is_connected(void)
{
    return s_net.events && (xEventGroupGetBits(s_net.events) & CONNECTED_BIT);
}

bool app_net_wait_connected(uint32_t timeout_ms)
{
    if (!s_net.events) {
        return false;
    }
    return xEventGroupWaitBits(s_net.events, CONNECTED_BIT, pdFALSE, pdTRUE,
                               pdMS_TO_TICKS(timeout_ms)) & CONNECTED_BIT;
}

bool app_net_time_valid(void)
{
    return time(NULL) > TIME_VALID_AFTER;
}

static bool buffer_reserve(app_net_buffer_t *buf, size_t need)
{
    if (need <= buf->cap) {
        return true;
    }
    if (need > buf->max + 1) {
        return false;
    }
    size_t ncap = buf->cap ? buf->cap : BUF_START;
    while (ncap < need) {
        ncap *= 2;
    }
    if (ncap > buf->max + 1) {
        ncap = buf->max + 1;
    }
    char *nb = heap_caps_realloc(buf->data, ncap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!nb) {
        return false;
    }
    buf->data = nb;
    buf->cap = ncap;
    return true;
}

int app_net_https_get(const char *url, app_net_buffer_t *buf)
{
    buf->len = 0;
    if (!buffer_reserve(buf, READ_CHUNK + 1)) {
        return -4;
    }
    buf->data[0] = '\0';
    esp_http_client_config_t cfg = {
        .url = url,
        .timeout_ms = HTTP_TIMEOUT_MS,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .buffer_size = READ_CHUNK,
        .buffer_size_tx = 1024,
        .user_agent = "esp-mosaico-nfl-touchdown/1.0",
    };
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    if (!c) {
        return -1;
    }
    esp_http_client_set_header(c, "Accept", "application/json");
    esp_err_t err = esp_http_client_open(c, 0);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "open failed: %s", esp_err_to_name(err));
        esp_http_client_cleanup(c);
        return -2;
    }
    (void)esp_http_client_fetch_headers(c);
    int status = esp_http_client_get_status_code(c);
    while (status == 200) {
        if (!buffer_reserve(buf, buf->len + READ_CHUNK + 1)) {
            status = buf->len + READ_CHUNK + 1 > buf->max + 1 ? -3 : -4;
            break;
        }
        int n = esp_http_client_read(c, buf->data + buf->len, (int)(buf->cap - buf->len - 1));
        if (n < 0) {
            status = -5;
            break;
        }
        if (n == 0) {
            break;
        }
        buf->len += (size_t)n;
    }
    esp_http_client_close(c);
    esp_http_client_cleanup(c);
    buf->data[buf->len] = '\0';
    return status;
}

void app_net_buffer_free(app_net_buffer_t *buf)
{
    heap_caps_free(buf->data);
    buf->data = NULL;
    buf->len = buf->cap = 0;
}
