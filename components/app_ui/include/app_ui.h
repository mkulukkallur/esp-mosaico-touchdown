// SPDX-License-Identifier: Apache-2.0
/* LVGL user interface: scoreboard pages, scrolling play ticker and the
 * full-screen touchdown celebration. All functions may be called from any
 * task after app_ui_start(); they take the BSP display lock internally. */
#pragma once

#include "esp_err.h"
#include "feed_model.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    APP_UI_STATUS_NO_WIFI,    /* no Wi-Fi saved in Vibe Mode */
    APP_UI_STATUS_CONNECTING, /* waiting for Wi-Fi / first data */
    APP_UI_STATUS_OK,
    APP_UI_STATUS_FEED_ERROR, /* feed unreachable; retrying */
} app_ui_status_t;

/* Called (in the LVGL task) when the user long-presses the screen. */
typedef void (*app_ui_demo_fn)(void *ctx);

/* Start the display and build the UI. favorite highlights and sorts first that
 * team's game ("" for none); the string must outlive the UI. */
esp_err_t app_ui_start(const char *favorite);

void app_ui_set_status(app_ui_status_t status);

/* Copy and show a scoreboard snapshot. */
void app_ui_set_board(const feed_scoreboard_t *board);

/* Queue a line for the play ticker (copied; the oldest line drops when full). */
void app_ui_push_play(const char *text);

/* Queue the touchdown celebration for event (copied). */
void app_ui_touchdown(const feed_event_t *event);

/* Register the long-press handler (a celebration preview). */
void app_ui_set_demo_handler(app_ui_demo_fn fn, void *ctx);

/* A sample touchdown event for previews: a team from the current board, or a
 * fixed sample when the board is empty. Fills *out. */
void app_ui_sample_touchdown(feed_event_t *out);

#ifdef __cplusplus
}
#endif
