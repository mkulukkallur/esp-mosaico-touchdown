// SPDX-License-Identifier: Apache-2.0
/* Scoreboard pages and the play ticker. The celebration lives in
 * ui_celebrate.c. */
#include "app_ui.h"

#include <stdio.h>
#include <string.h>

#include "bsp/esp_mosaico.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "ui_priv.h"

static const char *TAG = "app_ui";

#define ROWS_PER_PAGE 4
#define ROW_W 420
#define ROW_H 68
#define ROW_GAP 6
#define ROWS_Y 96
#define TICKER_Y 400
#define TICKER_H 46
#define DOTS_Y 458
#define PAGE_MS 8000
#define TICKER_PX_PER_S 120
#define TICKER_GAP_MS 400
#define TICKER_QUEUE 12
#define TICKER_TEXT 360
#define DISPLAY_TASK_STACK (16 * 1024)

#define COLOR_ROW 0x16213a
#define COLOR_ROW_FAV 0x1f2f52
#define COLOR_LIVE 0x22c55e
#define COLOR_DOWN 0xfacc15
#define COLOR_REDZONE 0xf87171
#define COLOR_BALL 0xc8a165
#define COLOR_TICKER 0x111a2e

extern const uint8_t k_ttf_bold_start[] asm("_binary_DejaVuSans_Bold_ttf_start");
extern const uint8_t k_ttf_bold_end[] asm("_binary_DejaVuSans_Bold_ttf_end");
extern const uint8_t k_ttf_reg_start[] asm("_binary_DejaVuSans_ttf_start");
extern const uint8_t k_ttf_reg_end[] asm("_binary_DejaVuSans_ttf_end");

typedef struct {
    lv_obj_t *box;
    lv_obj_t *away_bar, *away_abbr, *away_score, *away_ball;
    lv_obj_t *home_bar, *home_abbr, *home_score, *home_ball;
    lv_obj_t *detail, *down;
} ui_row_t;

/* Single owner: the LVGL objects and UI state below are only touched with the
 * display lock held. The board copy and ticker queue live in PSRAM. */
static struct {
    ui_fonts_t fonts;
    const char *favorite;
    app_ui_status_t status;
    lv_obj_t *title, *subtitle, *message;
    ui_row_t rows[ROWS_PER_PAGE];
    lv_obj_t *dots[FEED_MAX_GAMES / ROWS_PER_PAGE];
    lv_obj_t *ticker_band, *ticker_label;
    lv_timer_t *page_timer;
    feed_scoreboard_t *board;
    int order[FEED_MAX_GAMES];
    int page;
    char (*queue)[TICKER_TEXT];
    int q_head, q_count;
    bool ticker_running;
    app_ui_demo_fn demo_fn;
    void *demo_ctx;
} s_ui;

/* ---------- helpers ---------- */

const ui_fonts_t *ui_fonts(void)
{
    return &s_ui.fonts;
}

uint32_t ui_contrast_text(uint32_t bg)
{
    const uint32_t r = (bg >> 16) & 0xff, g = (bg >> 8) & 0xff, b = bg & 0xff;
    return (r * 299 + g * 587 + b * 114) / 1000 > 165 ? 0x111111 : 0xffffff;
}

static lv_font_t *mk_font(bool bold, int size, size_t cache)
{
    const uint8_t *start = bold ? k_ttf_bold_start : k_ttf_reg_start;
    const uint8_t *end = bold ? k_ttf_bold_end : k_ttf_reg_end;
    lv_font_t *f = lv_tiny_ttf_create_data_ex(start, (size_t)(end - start), size,
                                              LV_FONT_KERNING_NORMAL, cache);
    if (!f) {
        ESP_LOGE(TAG, "Font creation failed (%d px)", size);
    }
    return f;
}

static lv_obj_t *mk_label(lv_obj_t *parent, const lv_font_t *font, uint32_t color)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    lv_label_set_text(l, "");
    lv_obj_remove_flag(l, LV_OBJ_FLAG_CLICKABLE);
    return l;
}

static lv_obj_t *mk_box(lv_obj_t *parent, int w, int h, uint32_t color, int radius)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_size(o, w, h);
    lv_obj_set_style_bg_color(o, lv_color_hex(color), 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(o, radius, 0);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    return o;
}

static void set_hidden(lv_obj_t *o, bool hidden)
{
    if (hidden) {
        lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_remove_flag(o, LV_OBJ_FLAG_HIDDEN);
    }
}

/* ---------- scoreboard ---------- */

static int game_rank(const feed_game_t *g)
{
    if (s_ui.favorite[0] && feed_game_followed(g, s_ui.favorite)) {
        return 0;
    }
    switch (g->state) {
    case FEED_GAME_LIVE:
        return 1;
    case FEED_GAME_PRE:
        return 2;
    default:
        return 3;
    }
}

/* Live games first, then upcoming by kickoff, then finals. */
static void sort_games(void)
{
    const feed_scoreboard_t *b = s_ui.board;
    for (int i = 0; i < b->count; i++) {
        s_ui.order[i] = i;
    }
    for (int i = 1; i < b->count; i++) {
        const int v = s_ui.order[i];
        const feed_game_t *gv = &b->games[v];
        int j = i - 1;
        while (j >= 0) {
            const feed_game_t *gj = &b->games[s_ui.order[j]];
            const int rv = game_rank(gv), rj = game_rank(gj);
            if (rj < rv || (rj == rv && gj->kickoff <= gv->kickoff)) {
                break;
            }
            s_ui.order[j + 1] = s_ui.order[j];
            j--;
        }
        s_ui.order[j + 1] = v;
    }
}

static int page_count(void)
{
    const int n = s_ui.board->count;
    return n == 0 ? 0 : (n + ROWS_PER_PAGE - 1) / ROWS_PER_PAGE;
}

static void fill_side(lv_obj_t *bar, lv_obj_t *abbr, lv_obj_t *score, lv_obj_t *ball,
                      const feed_game_t *g, const feed_team_t *t, const feed_team_t *other)
{
    lv_obj_set_style_bg_color(bar, lv_color_hex(t->color), 0);
    lv_label_set_text(abbr, t->abbr);
    lv_label_set_text_fmt(score, "%d", t->score);
    set_hidden(score, g->state == FEED_GAME_PRE);
    const bool losing = g->state == FEED_GAME_FINAL && t->score < other->score;
    lv_obj_set_style_text_color(score, lv_color_hex(losing ? UI_MUTED : UI_TEXT), 0);
    lv_obj_set_style_text_color(abbr, lv_color_hex(losing ? UI_MUTED : UI_TEXT), 0);
    set_hidden(ball, g->state != FEED_GAME_LIVE || strcmp(g->possession, t->id) != 0);
}

static void fill_row(ui_row_t *r, const feed_game_t *g)
{
    const bool fav = s_ui.favorite[0] && feed_game_followed(g, s_ui.favorite);
    lv_obj_set_style_bg_color(r->box, lv_color_hex(fav ? COLOR_ROW_FAV : COLOR_ROW), 0);
    fill_side(r->away_bar, r->away_abbr, r->away_score, r->away_ball, g, &g->away, &g->home);
    fill_side(r->home_bar, r->home_abbr, r->home_score, r->home_ball, g, &g->home, &g->away);
    lv_label_set_text(r->detail, g->detail);
    lv_obj_set_style_text_color(r->detail,
                                lv_color_hex(g->state == FEED_GAME_LIVE ? COLOR_LIVE : UI_MUTED), 0);
    lv_label_set_text(r->down, g->state == FEED_GAME_LIVE ? g->down : "");
    lv_obj_set_style_text_color(r->down, lv_color_hex(g->red_zone ? COLOR_REDZONE : COLOR_DOWN), 0);
    set_hidden(r->box, false);
}

static void show_message(const char *text)
{
    lv_label_set_text(s_ui.message, text);
    set_hidden(s_ui.message, text == NULL || !text[0]);
}

static void render_page(void)
{
    const feed_scoreboard_t *b = s_ui.board;
    const int pages = page_count();
    if (s_ui.page >= pages) {
        s_ui.page = 0;
    }
    for (int i = 0; i < ROWS_PER_PAGE; i++) {
        const int idx = s_ui.page * ROWS_PER_PAGE + i;
        if (s_ui.status != APP_UI_STATUS_NO_WIFI && idx < b->count) {
            fill_row(&s_ui.rows[i], &b->games[s_ui.order[idx]]);
        } else {
            set_hidden(s_ui.rows[i].box, true);
        }
    }
    const int ndots = (int)(sizeof(s_ui.dots) / sizeof(s_ui.dots[0]));
    const int x0 = UI_SCREEN / 2 - (pages * 16) / 2;
    for (int i = 0; i < ndots; i++) {
        set_hidden(s_ui.dots[i], pages < 2 || i >= pages);
        lv_obj_set_pos(s_ui.dots[i], x0 + i * 16 + 4, DOTS_Y);
        lv_obj_set_style_bg_color(s_ui.dots[i],
                                  lv_color_hex(i == s_ui.page ? UI_TEXT : 0x475569), 0);
    }
}

static void render_header(void)
{
    const feed_scoreboard_t *b = s_ui.board;
    int live = 0;
    for (int i = 0; i < b->count; i++) {
        live += b->games[i].state == FEED_GAME_LIVE;
    }
    switch (s_ui.status) {
    case APP_UI_STATUS_NO_WIFI:
        lv_label_set_text(s_ui.subtitle, "Set up Wi-Fi in Vibe Mode");
        show_message("No Wi-Fi saved.\nOpen Vibe Mode and\nconnect to Wi-Fi first.");
        return;
    case APP_UI_STATUS_CONNECTING:
        lv_label_set_text(s_ui.subtitle, "Connecting\xE2\x80\xA6");
        break;
    case APP_UI_STATUS_FEED_ERROR:
        lv_label_set_text(s_ui.subtitle, "Scores unavailable, retrying");
        break;
    default:
        if (live) {
            lv_label_set_text_fmt(s_ui.subtitle, "Week %d  \xC2\xB7  %d live", b->week, live);
        } else {
            lv_label_set_text_fmt(s_ui.subtitle, "Week %d", b->week);
        }
        break;
    }
    lv_obj_set_style_text_color(s_ui.subtitle, lv_color_hex(live ? COLOR_LIVE : UI_MUTED), 0);
    if (b->count == 0) {
        show_message(s_ui.status == APP_UI_STATUS_OK ? "No NFL games on\nthe scoreboard"
                     : "Loading scores\xE2\x80\xA6");
    } else {
        show_message(NULL);
    }
}

static void on_page_timer(lv_timer_t *t)
{
    (void)t;
    if (page_count() > 1) {
        s_ui.page = (s_ui.page + 1) % page_count();
        render_page();
    }
}

/* ---------- ticker ---------- */

static void ticker_next(void);

static void ticker_done(lv_anim_t *a)
{
    (void)a;
    s_ui.ticker_running = false;
    ticker_next();
}

/* Idle line when no plays are queued: live scores, else upcoming games. */
static void idle_line(char *out, size_t n)
{
    const feed_scoreboard_t *b = s_ui.board;
    size_t len = 0;
    out[0] = '\0';
    for (int pass = 0; pass < 2 && len == 0; pass++) {
        const feed_game_state_t want = pass == 0 ? FEED_GAME_LIVE : FEED_GAME_PRE;
        for (int i = 0; i < b->count && len + 80 < n; i++) {
            const feed_game_t *g = &b->games[s_ui.order[i]];
            if (g->state != want) {
                continue;
            }
            if (want == FEED_GAME_LIVE) {
                len += (size_t)snprintf(out + len, n - len, "%s%s %d - %s %d (%s)",
                                        len ? "   \xE2\x80\xA2   " : "", g->away.abbr,
                                        g->away.score, g->home.abbr, g->home.score, g->detail);
            } else {
                len += (size_t)snprintf(out + len, n - len, "%s%s @ %s  %s",
                                        len ? "   \xE2\x80\xA2   " : "Next: ", g->away.abbr,
                                        g->home.abbr, g->detail);
            }
        }
    }
    if (len == 0) {
        snprintf(out, n, "Waiting for plays\xE2\x80\xA6");
    }
}

static void ticker_next(void)
{
    if (s_ui.ticker_running) {
        return;
    }
    static char line[TICKER_TEXT * 2];
    if (s_ui.q_count > 0) {
        snprintf(line, sizeof(line), "%s", s_ui.queue[s_ui.q_head]);
        s_ui.q_head = (s_ui.q_head + 1) % TICKER_QUEUE;
        s_ui.q_count--;
    } else {
        idle_line(line, sizeof(line));
    }
    lv_label_set_text(s_ui.ticker_label, line);
    lv_obj_update_layout(s_ui.ticker_label);
    const int32_t w = lv_obj_get_width(s_ui.ticker_label);
    const int32_t start = UI_SCREEN, end = -w;
    lv_obj_set_x(s_ui.ticker_label, start);

    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, s_ui.ticker_label);
    lv_anim_set_exec_cb(&a, (lv_anim_exec_xcb_t)lv_obj_set_x);
    lv_anim_set_values(&a, start, end);
    lv_anim_set_duration(&a, (uint32_t)((start - end) * 1000 / TICKER_PX_PER_S));
    lv_anim_set_delay(&a, TICKER_GAP_MS);
    lv_anim_set_completed_cb(&a, ticker_done);
    lv_anim_start(&a);
    s_ui.ticker_running = true;
}

/* ---------- touch ---------- */

static void on_tap(lv_event_t *e)
{
    (void)e;
    if (page_count() > 1) {
        s_ui.page = (s_ui.page + 1) % page_count();
        render_page();
        lv_timer_reset(s_ui.page_timer);
    }
}

static void on_long_press(lv_event_t *e)
{
    (void)e;
    if (s_ui.demo_fn) {
        s_ui.demo_fn(s_ui.demo_ctx);
    }
}

/* ---------- construction ---------- */

static void build_row(ui_row_t *r, lv_obj_t *scr, int y)
{
    const ui_fonts_t *f = &s_ui.fonts;
    r->box = mk_box(scr, ROW_W, ROW_H, COLOR_ROW, 14);
    lv_obj_set_pos(r->box, (UI_SCREEN - ROW_W) / 2, y);
    lv_obj_set_style_clip_corner(r->box, true, 0);

    r->away_bar = mk_box(r->box, 7, ROW_H, 0x334155, 0);
    lv_obj_align(r->away_bar, LV_ALIGN_LEFT_MID, 0, 0);
    r->away_abbr = mk_label(r->box, f->mid, UI_TEXT);
    lv_obj_align(r->away_abbr, LV_ALIGN_LEFT_MID, 18, 0);
    r->away_ball = mk_box(r->box, 14, 9, COLOR_BALL, LV_RADIUS_CIRCLE);
    lv_obj_align(r->away_ball, LV_ALIGN_LEFT_MID, 30, 22);
    r->away_score = mk_label(r->box, f->big, UI_TEXT);
    lv_obj_align(r->away_score, LV_ALIGN_LEFT_MID, 92, 0);

    r->home_bar = mk_box(r->box, 7, ROW_H, 0x334155, 0);
    lv_obj_align(r->home_bar, LV_ALIGN_RIGHT_MID, 0, 0);
    r->home_abbr = mk_label(r->box, f->mid, UI_TEXT);
    lv_obj_align(r->home_abbr, LV_ALIGN_RIGHT_MID, -18, 0);
    r->home_ball = mk_box(r->box, 14, 9, COLOR_BALL, LV_RADIUS_CIRCLE);
    lv_obj_align(r->home_ball, LV_ALIGN_RIGHT_MID, -30, 22);
    r->home_score = mk_label(r->box, f->big, UI_TEXT);
    lv_obj_align(r->home_score, LV_ALIGN_RIGHT_MID, -92, 0);

    r->detail = mk_label(r->box, f->small, UI_MUTED);
    lv_obj_set_width(r->detail, 150);
    lv_obj_set_style_text_align(r->detail, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(r->detail, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_align(r->detail, LV_ALIGN_CENTER, 0, -11);
    r->down = mk_label(r->box, f->tiny, COLOR_DOWN);
    lv_obj_set_width(r->down, 150);
    lv_obj_set_style_text_align(r->down, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(r->down, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_align(r->down, LV_ALIGN_CENTER, 0, 13);
    set_hidden(r->box, true);
}

static bool create_fonts(void)
{
    ui_fonts_t *f = &s_ui.fonts;
    f->huge = mk_font(true, 84, 24);
    f->big = mk_font(true, 34, 48);
    f->mid = mk_font(true, 24, 64);
    f->ticker = mk_font(false, 22, 128);
    f->small = mk_font(false, 16, 96);
    f->tiny = mk_font(false, 14, 96);
    return f->huge && f->big && f->mid && f->ticker && f->small && f->tiny;
}

static void build_ui(void)
{
    lv_obj_t *scr = lv_screen_active();
    lv_obj_set_style_bg_color(scr, lv_color_hex(UI_BG), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    const ui_fonts_t *f = &s_ui.fonts;

    s_ui.title = mk_label(scr, f->mid, UI_TEXT);
    lv_label_set_text(s_ui.title, "NFL LIVE");
    lv_obj_align(s_ui.title, LV_ALIGN_TOP_MID, 0, 30);
    s_ui.subtitle = mk_label(scr, f->small, UI_MUTED);
    lv_obj_align(s_ui.subtitle, LV_ALIGN_TOP_MID, 0, 62);

    for (int i = 0; i < ROWS_PER_PAGE; i++) {
        build_row(&s_ui.rows[i], scr, ROWS_Y + i * (ROW_H + ROW_GAP));
    }
    s_ui.message = mk_label(scr, f->mid, UI_MUTED);
    lv_obj_set_style_text_align(s_ui.message, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(s_ui.message, LV_ALIGN_CENTER, 0, -10);

    s_ui.ticker_band = mk_box(scr, UI_SCREEN, TICKER_H, COLOR_TICKER, 0);
    lv_obj_set_pos(s_ui.ticker_band, 0, TICKER_Y);
    s_ui.ticker_label = mk_label(s_ui.ticker_band, f->ticker, UI_TEXT);
    lv_label_set_long_mode(s_ui.ticker_label, LV_LABEL_LONG_MODE_CLIP);
    lv_obj_set_width(s_ui.ticker_label, LV_SIZE_CONTENT);
    lv_obj_align(s_ui.ticker_label, LV_ALIGN_LEFT_MID, UI_SCREEN, 0);

    for (size_t i = 0; i < sizeof(s_ui.dots) / sizeof(s_ui.dots[0]); i++) {
        s_ui.dots[i] = mk_box(scr, 8, 8, 0x475569, LV_RADIUS_CIRCLE);
        set_hidden(s_ui.dots[i], true);
    }

    lv_obj_add_flag(scr, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(scr, on_tap, LV_EVENT_SHORT_CLICKED, NULL);
    lv_obj_add_event_cb(scr, on_long_press, LV_EVENT_LONG_PRESSED, NULL);
    s_ui.page_timer = lv_timer_create(on_page_timer, PAGE_MS, NULL);
    ui_celebrate_init();
    render_header();
    render_page();
    ticker_next();
}

esp_err_t app_ui_start(const char *favorite)
{
    s_ui.favorite = favorite ? favorite : "";
    s_ui.status = APP_UI_STATUS_CONNECTING;
    s_ui.board = heap_caps_calloc(1, sizeof(feed_scoreboard_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_ui.queue = heap_caps_calloc(TICKER_QUEUE, TICKER_TEXT, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_ui.board || !s_ui.queue) {
        return ESP_ERR_NO_MEM;
    }
    /* Larger LVGL task stack than the adapter default: Tiny TTF rasterises
     * glyphs inside LVGL timers. */
    bsp_display_config_t disp_cfg = BSP_DISPLAY_DEFAULT_CONFIG();
    disp_cfg.task_stack_size = DISPLAY_TASK_STACK;
    if (!bsp_display_start_with_config(&disp_cfg)) {
        return ESP_FAIL;
    }
    if (!bsp_display_lock(-1)) {
        return ESP_ERR_TIMEOUT;
    }
    esp_err_t err = ESP_OK;
    if (create_fonts()) {
        build_ui();
    } else {
        err = ESP_ERR_NO_MEM;
    }
    bsp_display_unlock();
    return err;
}

void app_ui_set_status(app_ui_status_t status)
{
    if (!bsp_display_lock(-1)) {
        return;
    }
    if (s_ui.status != status) {
        s_ui.status = status;
        render_header();
        render_page();
    }
    bsp_display_unlock();
}

void app_ui_set_board(const feed_scoreboard_t *board)
{
    if (!s_ui.board || !bsp_display_lock(-1)) {
        return;
    }
    memcpy(s_ui.board, board, sizeof(*board));
    sort_games();
    render_header();
    render_page();
    bsp_display_unlock();
}

void app_ui_push_play(const char *text)
{
    if (!s_ui.queue || !bsp_display_lock(-1)) {
        return;
    }
    if (s_ui.q_count == TICKER_QUEUE) {
        /* Keep the newest plays: drop the oldest waiting line. */
        s_ui.q_head = (s_ui.q_head + 1) % TICKER_QUEUE;
        s_ui.q_count--;
    }
    const int tail = (s_ui.q_head + s_ui.q_count) % TICKER_QUEUE;
    snprintf(s_ui.queue[tail], TICKER_TEXT, "%s", text);
    s_ui.q_count++;
    bsp_display_unlock();
}

void app_ui_touchdown(const feed_event_t *event)
{
    if (!bsp_display_lock(-1)) {
        return;
    }
    ui_celebrate_queue(event);
    bsp_display_unlock();
}

void app_ui_set_demo_handler(app_ui_demo_fn fn, void *ctx)
{
    if (!bsp_display_lock(-1)) {
        return;
    }
    s_ui.demo_fn = fn;
    s_ui.demo_ctx = ctx;
    bsp_display_unlock();
}

void app_ui_sample_touchdown(feed_event_t *out)
{
    memset(out, 0, sizeof(*out));
    out->kind = FEED_EVENT_TOUCHDOWN;
    if (!bsp_display_lock(-1)) {
        return;
    }
    const feed_scoreboard_t *b = s_ui.board;
    if (b && b->count > 0) {
        const feed_game_t *g = &b->games[s_ui.order[0]];
        out->team = g->away;
        out->opponent = g->home;
        snprintf(out->text, sizeof(out->text), "Preview  \xC2\xB7  %s @ %s", g->away.abbr,
                 g->home.abbr);
    } else {
        out->team = (feed_team_t) {
            .abbr = "NFL", .name = "Touchdown", .color = 0x013369, .alt_color = 0xd50a0a
        };
        out->opponent = out->team;
        snprintf(out->text, sizeof(out->text), "Preview");
    }
    bsp_display_unlock();
}
