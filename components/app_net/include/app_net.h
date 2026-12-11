// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Start Wi-Fi station mode with RAM-only credentials, auto-reconnect and SNTP.
 * Call once from task context after nvs_flash_init(). The strings are copied. */
esp_err_t app_net_start(const char *ssid, const char *password);

/* True while the station has an IP address. Any task. */
bool app_net_is_connected(void);

/* Block up to timeout_ms for an IP address. Returns the connection state. */
bool app_net_wait_connected(uint32_t timeout_ms);

/* True once SNTP has set the clock (UTC). */
bool app_net_time_valid(void);

/* Growable response buffer, allocated in PSRAM. Zero-initialise before first
 * use; max is the largest body accepted (bytes). Owned by the caller. */
typedef struct {
    char *data;
    size_t len;
    size_t cap;
    size_t max;
} app_net_buffer_t;

/* HTTPS GET into buf (NUL-terminated). Returns the HTTP status code, or a
 * negative value on transport error, oversize body or allocation failure.
 * Blocking (up to the 10 s timeout per read); call from a worker task. */
int app_net_https_get(const char *url, app_net_buffer_t *buf);

void app_net_buffer_free(app_net_buffer_t *buf);

#ifdef __cplusplus
}
#endif
