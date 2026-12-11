// SPDX-License-Identifier: Apache-2.0
/*
 * ESP-Mosaico NFL Touchdown
 * Live NFL scoreboard with a scrolling line of plays; shouts "TouchDown!!"
 * with an animation whenever a team scores a touchdown.
 *
 * Composition root: starts Recovery support first so the board can always
 * return to Vibe Mode, then wires the feed's events to the UI and sound.
 */
#include "app_config.h"
#include "app_net.h"
#include "app_sound.h"
#include "app_ui.h"
#include "esp_iris.h"
#include "esp_log.h"
#include "feed_service.h"
#include "iris_ota_support.h"
#include "mbedtls/platform_util.h"
#include "nvs_flash.h"
#include "sdkconfig.h"

static const char *TAG = "nfl_touchdown";

static void on_event(const feed_event_t *event, void *ctx)
{
    (void)ctx;
    if (event->kind == FEED_EVENT_TOUCHDOWN) {
        ESP_LOGI(TAG, "TOUCHDOWN %s! %s", event->team.abbr, event->text);
        app_ui_touchdown(event);
        app_sound_touchdown();
    } else {
        ESP_LOGI(TAG, "Play: %s", event->text);
        app_ui_push_play(event->text);
    }
}

static void on_board(const feed_scoreboard_t *board, void *ctx)
{
    (void)ctx;
    app_ui_set_board(board);
}

static void on_status(feed_status_t status, void *ctx)
{
    (void)ctx;
    app_ui_set_status(status == FEED_STATUS_OK           ? APP_UI_STATUS_OK
                      : status == FEED_STATUS_CONNECTING ? APP_UI_STATUS_CONNECTING
                                                         : APP_UI_STATUS_FEED_ERROR);
}

/* Long-press preview, in the LVGL task: the UI lock is already held there, so
 * fill the sample before queueing (both calls lock recursively). */
static void on_demo(void *ctx)
{
    (void)ctx;
    static feed_event_t sample;
    app_ui_sample_touchdown(&sample);
    app_ui_touchdown(&sample);
    app_sound_touchdown();
}

void app_main(void)
{
    ESP_ERROR_CHECK_WITHOUT_ABORT(esp_iris_boot_probe());
    ESP_ERROR_CHECK(nvs_flash_init());
    /* Vibe Mode / update support must stay reachable whatever happens next. */
    iris_ota_support_start();

    const char *favorite = CONFIG_TD_FAVORITE_TEAM;
    esp_err_t err = app_ui_start(favorite);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "UI unavailable (%s); Vibe Mode RPC remains active", esp_err_to_name(err));
        return;
    }
    ESP_ERROR_CHECK_WITHOUT_ABORT(app_sound_init());
    app_ui_set_demo_handler(on_demo, NULL);

    app_config_wifi_t wifi;
    err = app_config_load_wifi(&wifi);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "No usable Wi-Fi in Vibe Mode (%s)", esp_err_to_name(err));
        app_ui_set_status(APP_UI_STATUS_NO_WIFI);
        return;
    }
    err = app_net_start(wifi.ssid, wifi.password);
    mbedtls_platform_zeroize(&wifi, sizeof(wifi));
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Wi-Fi start failed (%s)", esp_err_to_name(err));
        app_ui_set_status(APP_UI_STATUS_FEED_ERROR);
        return;
    }

    const feed_service_config_t feed = {
        .on_board = on_board,
        .on_status = on_status,
        .on_event = on_event,
        .favorite = favorite,
    };
    ESP_ERROR_CHECK(feed_service_start(&feed));
    ESP_LOGI(TAG, "NFL Touchdown running%s%s", favorite[0] ? ", following " : "", favorite);
}
