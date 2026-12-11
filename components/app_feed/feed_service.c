// SPDX-License-Identifier: Apache-2.0
#include "feed_service.h"

#include <string.h>
#include <time.h>

#include "app_net.h"
#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"

static const char *TAG = "feed";

#define SCOREBOARD_URL "https://site.api.espn.com/apis/site/v2/sports/football/nfl/scoreboard"
#define RESPONSE_MAX (768 * 1024)
#define TASK_STACK 8192
#define TASK_PRIO 4
#define RETRY_S 20
#define IDLE_POLL_S 600          /* nothing live and no kickoff soon */
#define NO_GAMES_POLL_S 3600     /* empty scoreboard (off-season) */
#define PRE_KICKOFF_LEAD_S 300   /* start live polling this long before kickoff */
#define MIN_IDLE_POLL_S 30
/* Longer gaps (Wi-Fi loss) could merge several scores into one jump, so
 * events are only reported between polls closer together than this. */
#define MAX_DIFF_GAP_US (120LL * 1000 * 1000)

/* Single owner: the feed task, created once in feed_service_start(). */
typedef struct {
    feed_service_config_t cfg;
    app_net_buffer_t response;
    feed_scoreboard_t *boards[2];
    int current;
    bool have_baseline;
    int64_t last_ok_us;
} feed_service_t;

static void *json_malloc(size_t n)
{
    void *p = heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return p ? p : heap_caps_malloc(n, MALLOC_CAP_8BIT);
}

static void json_free(void *p)
{
    heap_caps_free(p);
}

static void report_status(feed_service_t *s, feed_status_t st)
{
    if (s->cfg.on_status) {
        s->cfg.on_status(st, s->cfg.ctx);
    }
}

static uint32_t next_delay_s(const feed_scoreboard_t *board)
{
    if (feed_any_live(board)) {
        return CONFIG_TD_POLL_LIVE_SEC;
    }
    if (board->count == 0) {
        return NO_GAMES_POLL_S;
    }
    if (!app_net_time_valid()) {
        return MIN_IDLE_POLL_S;
    }
    const int64_t now = (int64_t)time(NULL);
    const int64_t kickoff = feed_next_kickoff(board, now);
    if (kickoff == 0) {
        return IDLE_POLL_S;
    }
    int64_t wait = kickoff - PRE_KICKOFF_LEAD_S - now;
    if (wait < MIN_IDLE_POLL_S) {
        /* Kickoff is close or late: watch for the game going live. */
        return wait < -PRE_KICKOFF_LEAD_S ? MIN_IDLE_POLL_S * 2 : MIN_IDLE_POLL_S;
    }
    return wait > IDLE_POLL_S ? IDLE_POLL_S : (uint32_t)wait;
}

/* One poll: returns the delay before the next one, in seconds. */
static uint32_t poll_once(feed_service_t *s)
{
    if (!app_net_wait_connected(30000)) {
        report_status(s, FEED_STATUS_CONNECTING);
        return 1;
    }
    const int status = app_net_https_get(SCOREBOARD_URL, &s->response);
    feed_scoreboard_t *cur = s->boards[s->current ^ 1];
    if (status != 200 || !feed_parse(s->response.data, cur)) {
        ESP_LOGW(TAG, "Scoreboard fetch failed (HTTP %d, %u bytes)", status,
                 (unsigned)s->response.len);
        report_status(s, FEED_STATUS_ERROR);
        return RETRY_S;
    }
    const int64_t now_us = esp_timer_get_time();
    const feed_scoreboard_t *prev = s->boards[s->current];
    int events = 0;
    if (s->have_baseline && now_us - s->last_ok_us <= MAX_DIFF_GAP_US) {
        events = feed_diff(prev, cur, s->cfg.favorite, s->cfg.on_event, s->cfg.ctx);
    }
    s->current ^= 1;
    s->have_baseline = true;
    s->last_ok_us = now_us;
    report_status(s, FEED_STATUS_OK);
    if (s->cfg.on_board) {
        s->cfg.on_board(cur, s->cfg.ctx);
    }
    const uint32_t delay = next_delay_s(cur);
    ESP_LOGI(TAG, "Week %d: %d games, %s, %d events (%u bytes); next poll in %us", cur->week,
             cur->count, feed_any_live(cur) ? "live" : "none live", events,
             (unsigned)s->response.len, (unsigned)delay);
    return delay;
}

static void feed_task(void *arg)
{
    feed_service_t *s = arg;
    for (;;) {
        const uint32_t delay_s = poll_once(s);
        vTaskDelay(pdMS_TO_TICKS(delay_s * 1000));
    }
}

esp_err_t feed_service_start(const feed_service_config_t *config)
{
    static feed_service_t *s_service;
    if (!config || !config->on_event || s_service) {
        return ESP_ERR_INVALID_ARG;
    }
    feed_service_t *s = heap_caps_calloc(1, sizeof(*s), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s) {
        return ESP_ERR_NO_MEM;
    }
    for (int i = 0; i < 2; i++) {
        s->boards[i] = heap_caps_calloc(1, sizeof(feed_scoreboard_t),
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    if (!s->boards[0] || !s->boards[1]) {
        heap_caps_free(s->boards[0]);
        heap_caps_free(s->boards[1]);
        heap_caps_free(s);
        return ESP_ERR_NO_MEM;
    }
    s->cfg = *config;
    if (!s->cfg.favorite) {
        s->cfg.favorite = "";
    }
    s->response.max = RESPONSE_MAX;
    /* Global hook: cJSON's many small nodes must not exhaust internal RAM. */
    cJSON_Hooks hooks = {.malloc_fn = json_malloc, .free_fn = json_free};
    cJSON_InitHooks(&hooks);
    if (xTaskCreate(feed_task, "feed", TASK_STACK, s, TASK_PRIO, NULL) != pdPASS) {
        heap_caps_free(s->boards[0]);
        heap_caps_free(s->boards[1]);
        heap_caps_free(s);
        return ESP_ERR_NO_MEM;
    }
    s_service = s;
    return ESP_OK;
}
