// SPDX-License-Identifier: Apache-2.0
/* Polls the scoreboard feed in its own task and reports each snapshot and the
 * plays/touchdowns found since the previous one. */
#pragma once

#include "esp_err.h"
#include "feed_model.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    FEED_STATUS_CONNECTING, /* waiting for Wi-Fi */
    FEED_STATUS_OK,         /* last poll succeeded */
    FEED_STATUS_ERROR,      /* last poll failed; retrying */
} feed_status_t;

/* Callbacks run in the feed task. They must not block for long; board is only
 * valid during the call (copy what you need). */
typedef struct {
    void (*on_board)(const feed_scoreboard_t *board, void *ctx);
    void (*on_status)(feed_status_t status, void *ctx);
    feed_event_fn on_event;
    void *ctx;
    const char *favorite; /* team abbreviation, or "" for every game; must outlive the service */
} feed_service_config_t;

/* Start the polling task. Call once; config is copied. */
esp_err_t feed_service_start(const feed_service_config_t *config);

#ifdef __cplusplus
}
#endif
