// SPDX-License-Identifier: Apache-2.0
/* Scoreboard and play ticker. The screen never pages:
 *  - one current game: a large view with clock, down & distance and possession;
 *  - several current games: a fixed grid with every game's score;
 *  - no game live: the next game (or the latest final) in the large view.
 * Objects are created once; a board update only changes text, and the grid is
 * re-laid out only when the set of games shown changes. The celebration lives
 * in ui_celebrate.c. */
#include "app_ui.h"

#include <stdio.h>
#include <string.h>

#include "bsp/esp_mosaico.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "ui_priv.h"

static const char *TAG = "app_ui";

#define AREA_X 30
#define AREA_Y 96
#define AREA_W 420
#define AREA_H 296
#define GRID_GAP 6
#define GRID_ONE_COLUMN_MAX 4
#define GRID_ROW_MAX_H 70
#define TICKER_Y 400
#define TICKER_H 46
#define TICKER_PX_PER_S 120
#define TICKER_GAP_MS 400
#define TICKER_QUEUE 12
#define TICKER_TEXT 360
#define DISPLAY_TASK_STACK (16 * 1024)
#define COL_AWAY_X 130
#define COL_HOME_X 350

#define COLOR_CELL 0x16213a
#define COLOR_CELL_FAV 0x1f2f52
#define COLOR_LIVE 0x22c55e
#define COLOR_DOWN 0xfacc15
#define COLOR_REDZONE 0xf87171
#define COLOR_BALL 0xc8a165
#define COLOR_TICKER 0x111a2e

extern const uint8_t k_ttf_bold_start[] asm("_binary_DejaVuSans_Bold_ttf_start");
extern const uint8_t k_ttf_bold_end[] asm("_binary_DejaVuSans_Bold_ttf_end");
extern const uint8_t k_ttf_reg_start[] asm("_binary_DejaVuSans_ttf_start");
extern const uint8_t k_ttf_reg_end[] asm("_binary_DejaVuSans_ttf_end");

typedef enum {
    VIEW_EMPTY,
    VIEW_SINGLE,
    VIEW_GRID,
} view_t;

typedef struct {
    lv_obj_t *bar, *abbr, *name, *score, *ball;
} single_side_t;

typedef struct {
    lv_obj_t *root;
    single_side_t away, home;
    lv_obj_t *at, *down;
} single_view_t;

typedef struct {
    lv_obj_t *box;
    lv_obj_t *away_bar, *away_abbr, *away_score;
    lv_obj_t *home_bar, *home_abbr, *home_score;
    lv_obj_t *dash;
} grid_cell_t;

/* Single owner: the LVGL objects and UI state below are only touched with the
 * display lock held. The board copy and ticker queue live in PSRAM. */
static struct {
    ui_fonts_t fonts;
    lv_font_t *grid_abbr, *grid_score; /* resized to the grid's row height */
    const char *favorite;
    app_ui_status_t status;
    lv_obj_t *content; /* everything but the celebration; hidden while it plays */
    lv_obj_t *title, *subtitle, *message;
    single_view_t single;
    grid_cell_t cells[FEED_MAX_GAMES];
    lv_obj_t *ticker_label;
    feed_scoreboard_t *board;
    int shown[FEED_MAX_GAMES]; /* indices into board of the games on screen */
    int shown_count;
    view_t view;
    char layout_key[FEED_MAX_GAMES * 16]; /* ids shown; relayout only on change */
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
    if (hidden != lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN)) {
        if (hidden) {
            lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_remove_flag(o, LV_OBJ_FLAG_HIDDEN);
        }
    }
}

/* Only touch a label when its text really changes: no needless redraws. */
static void set_text(lv_obj_t *l, const char *text)
{
    if (strcmp(lv_label_get_text(l), text) != 0) {
        lv_label_set_text(l, text);
    }
}

static void set_int(lv_obj_t *l, int v)
{
    char buf[12];
    snprintf(buf, sizeof(buf), "%d", v);
    set_text(l, buf);
}

static void set_color(lv_obj_t *o, lv_style_prop_t prop, uint32_t color)
{
    lv_style_value_t v = {.color = lv_color_hex(color)};
    if (!lv_color_eq(lv_obj_get_style_prop(o, 0, prop).color, v.color)) {
        lv_obj_set_local_style_prop(o, prop, v, 0);
    }
}

static bool is_fav(const feed_game_t *g)
{
    return s_ui.favorite[0] && feed_game_followed(g, s_ui.favorite);
}

/* ---------- choosing what to show ---------- */

/* Live games (favorite first, then kickoff order); else the next game; else
 * the most recent final. */
static void choose_games(void)
{
    const feed_scoreboard_t *b = s_ui.board;
    s_ui.shown_count = 0;
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < b->count; i++) {
            const feed_game_t *g = &b->games[i];
            if (g->state == FEED_GAME_LIVE && is_fav(g) == (pass == 0)) {
                s_ui.shown[s_ui.shown_count++] = i;
            }
        }
    }
    if (s_ui.shown_count > 0) {
        return;
    }
    int best = -1;
    for (int i = 0; i < b->count; i++) {
        const feed_game_t *g = &b->games[i];
        if (g->state != FEED_GAME_PRE) {
            continue;
        }
        const feed_game_t *cur = best >= 0 ? &b->games[best] : NULL;
        if (!cur || (is_fav(g) && !is_fav(cur)) ||
                (is_fav(g) == is_fav(cur) && g->kickoff < cur->kickoff)) {
            best = i;
        }
    }
    for (int i = 0; best < 0 && i < b->count; i++) {
        if (b->games[i].state == FEED_GAME_FINAL) {
            best = i; /* keep the latest kickoff among finals */
            for (int j = i + 1; j < b->count; j++) {
                if (b->games[j].state == FEED_GAME_FINAL &&
                        b->games[j].kickoff > b->games[best].kickoff) {
                    best = j;
                }
            }
        }
    }
    if (best >= 0) {
        s_ui.shown[s_ui.shown_count++] = best;
    }
}

/* ---------- single game view ---------- */

static void fill_single_side(single_side_t *s, const feed_game_t *g, const feed_team_t *t,
                             const feed_team_t *other)
{
    set_color(s->bar, LV_STYLE_BG_COLOR, t->color);
    set_text(s->abbr, t->abbr);
    set_text(s->name, t->name);
    set_int(s->score, t->score);
    set_hidden(s->score, g->state == FEED_GAME_PRE);
    const bool losing = g->state == FEED_GAME_FINAL && t->score < other->score;
    set_color(s->score, LV_STYLE_TEXT_COLOR, losing ? UI_MUTED : UI_TEXT);
    set_hidden(s->ball, g->state != FEED_GAME_LIVE || strcmp(g->possession, t->id) != 0);
}

static void fill_single(const feed_game_t *g)
{
    single_view_t *v = &s_ui.single;
    fill_single_side(&v->away, g, &g->away, &g->home);
    fill_single_side(&v->home, g, &g->home, &g->away);
    set_text(s_ui.title, g->state == FEED_GAME_LIVE ? "LIVE"
             : g->state == FEED_GAME_PRE ? "NEXT GAME" : "FINAL");
    set_color(s_ui.title, LV_STYLE_TEXT_COLOR, g->state == FEED_GAME_LIVE ? COLOR_LIVE : UI_TEXT);
    set_text(s_ui.subtitle, g->detail);
    set_text(v->down, g->state == FEED_GAME_LIVE ? g->down : "");
    set_color(v->down, LV_STYLE_TEXT_COLOR, g->red_zone ? COLOR_REDZONE : COLOR_DOWN);
}

/* ---------- grid view ---------- */

static void layout_grid(int n)
{
    const int cols = n <= GRID_ONE_COLUMN_MAX ? 1 : 2;
    const int rows = (n + cols - 1) / cols;
    int h = (AREA_H - GRID_GAP * (rows - 1)) / rows;
    if (h > GRID_ROW_MAX_H) {
        h = GRID_ROW_MAX_H;
    }
    const int w = (AREA_W - GRID_GAP * (cols - 1)) / cols;
    const int total_h = rows * h + (rows - 1) * GRID_GAP;
    const int y0 = AREA_Y + (AREA_H - total_h) / 2;
    /* Scores about 60% of the row height; abbreviations a bit smaller. */
    int score_px = h * 6 / 10;
    if (score_px > 36) {
        score_px = 36;
    }
    if (cols == 2 && score_px > 28) {
        score_px = 28;
    }
    lv_tiny_ttf_set_size(s_ui.grid_score, score_px);
    lv_tiny_ttf_set_size(s_ui.grid_abbr, score_px * 3 / 4);
    /* Labels using the resized fonts must be re-measured. */
    lv_obj_report_style_change(NULL);
    const int inset = cols == 1 ? 18 : 12;
    const int score_off = cols == 1 ? 50 : 26;

    for (int i = 0; i < FEED_MAX_GAMES; i++) {
        grid_cell_t *c = &s_ui.cells[i];
        if (i >= n) {
            set_hidden(c->box, true);
            continue;
        }
        lv_obj_set_size(c->box, w, h);
        lv_obj_set_pos(c->box, AREA_X + (i % cols) * (w + GRID_GAP), y0 + (i / cols) * (h + GRID_GAP));
        lv_obj_set_height(c->away_bar, h);
        lv_obj_set_height(c->home_bar, h);
        lv_obj_align(c->away_abbr, LV_ALIGN_LEFT_MID, inset, 0);
        lv_obj_align(c->home_abbr, LV_ALIGN_RIGHT_MID, -inset, 0);
        lv_obj_align(c->away_score, LV_ALIGN_RIGHT_MID, -(w / 2 + score_off / 2), 0);
        lv_obj_align(c->home_score, LV_ALIGN_LEFT_MID, w / 2 + score_off / 2, 0);
        lv_obj_align(c->dash, LV_ALIGN_CENTER, 0, 0);
        set_hidden(c->box, false);
    }
}

static void fill_cell(grid_cell_t *c, const feed_game_t *g)
{
    set_color(c->box, LV_STYLE_BG_COLOR, is_fav(g) ? COLOR_CELL_FAV : COLOR_CELL);
    set_color(c->away_bar, LV_STYLE_BG_COLOR, g->away.color);
    set_color(c->home_bar, LV_STYLE_BG_COLOR, g->home.color);
    set_text(c->away_abbr, g->away.abbr);
    set_text(c->home_abbr, g->home.abbr);
    set_int(c->away_score, g->away.score);
    set_int(c->home_score, g->home.score);
}

/* ---------- render ---------- */

static void show_message(const char *text)
{
    set_text(s_ui.message, text ? text : "");
    set_hidden(s_ui.message, text == NULL || !text[0]);
}

static void build_layout_key(char *key, size_t n)
{
    size_t len = (size_t)snprintf(key, n, "%d:", s_ui.status == APP_UI_STATUS_NO_WIFI);
    for (int i = 0; i < s_ui.shown_count && len < n; i++) {
        len += (size_t)snprintf(key + len, n - len, "%s,", s_ui.board->games[s_ui.shown[i]].id);
    }
}

static void render(void)
{
    choose_games();
    const int n = s_ui.status == APP_UI_STATUS_NO_WIFI ? 0 : s_ui.shown_count;
    const view_t view = n == 0 ? VIEW_EMPTY : n == 1 ? VIEW_SINGLE : VIEW_GRID;

    char key[sizeof(s_ui.layout_key)];
    build_layout_key(key, sizeof(key));
    const bool relayout = view != s_ui.view || strcmp(key, s_ui.layout_key) != 0;
    if (relayout) {
        strcpy(s_ui.layout_key, key);
        s_ui.view = view;
        set_hidden(s_ui.single.root, view != VIEW_SINGLE);
        if (view == VIEW_GRID) {
            layout_grid(n);
        } else {
            for (int i = 0; i < FEED_MAX_GAMES; i++) {
                set_hidden(s_ui.cells[i].box, true);
            }
        }
    }

    if (view == VIEW_SINGLE) {
        fill_single(&s_ui.board->games[s_ui.shown[0]]);
    } else if (view == VIEW_GRID) {
        for (int i = 0; i < n; i++) {
            fill_cell(&s_ui.cells[i], &s_ui.board->games[s_ui.shown[i]]);
        }
        set_text(s_ui.title, "LIVE");
        set_color(s_ui.title, LV_STYLE_TEXT_COLOR, COLOR_LIVE);
        char sub[32];
        snprintf(sub, sizeof(sub), "%d games", n);
        set_text(s_ui.subtitle, sub);
    } else {
        set_text(s_ui.title, "NFL");
        set_color(s_ui.title, LV_STYLE_TEXT_COLOR, UI_TEXT);
        set_text(s_ui.subtitle, "");
    }

    switch (s_ui.status) {
    case APP_UI_STATUS_NO_WIFI:
        show_message("No Wi-Fi saved.\nOpen Vibe Mode and\nconnect to Wi-Fi first.");
        break;
    case APP_UI_STATUS_CONNECTING:
        show_message(n ? NULL : "Connecting\xE2\x80\xA6");
        break;
    case APP_UI_STATUS_FEED_ERROR:
        show_message(n ? NULL : "Scores unavailable,\nretrying\xE2\x80\xA6");
        break;
    default:
        show_message(n ? NULL : "No NFL games\nscheduled");
        break;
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

/* Idle line when no plays are queued: the scores of the games on screen. */
static void idle_line(char *out, size_t n)
{
    size_t len = 0;
    out[0] = '\0';
    for (int i = 0; i < s_ui.shown_count && len + 80 < n; i++) {
        const feed_game_t *g = &s_ui.board->games[s_ui.shown[i]];
        if (g->state == FEED_GAME_PRE) {
            len += (size_t)snprintf(out + len, n - len, "%s%s @ %s  \xC2\xB7  %s",
                                    len ? "   \xE2\x80\xA2   " : "Next: ", g->away.abbr,
                                    g->home.abbr, g->detail);
        } else {
            len += (size_t)snprintf(out + len, n - len, "%s%s %d - %s %d (%s)",
                                    len ? "   \xE2\x80\xA2   " : "", g->away.abbr, g->away.score,
                                    g->home.abbr, g->home.score, g->detail);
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

void ui_board_set_hidden(bool hidden)
{
    if (s_ui.content) {
        set_hidden(s_ui.content, hidden);
    }
}

/* ---------- touch ---------- */

static void on_long_press(lv_event_t *e)
{
    (void)e;
    if (s_ui.demo_fn) {
        s_ui.demo_fn(s_ui.demo_ctx);
    }
}

/* ---------- construction ---------- */

static void build_single_side(single_side_t *s, lv_obj_t *root, int cx)
{
    const ui_fonts_t *f = &s_ui.fonts;
    s->bar = mk_box(root, 150, 10, 0x334155, 5);
    lv_obj_align(s->bar, LV_ALIGN_TOP_MID, cx - UI_SCREEN / 2, 108);
    s->abbr = mk_label(root, f->xl, UI_TEXT);
    lv_obj_align(s->abbr, LV_ALIGN_TOP_MID, cx - UI_SCREEN / 2, 126);
    s->name = mk_label(root, f->small, UI_MUTED);
    lv_obj_align(s->name, LV_ALIGN_TOP_MID, cx - UI_SCREEN / 2, 176);
    s->score = mk_label(root, f->huge, UI_TEXT);
    lv_obj_align(s->score, LV_ALIGN_TOP_MID, cx - UI_SCREEN / 2, 202);
    s->ball = mk_box(root, 26, 16, COLOR_BALL, LV_RADIUS_CIRCLE);
    lv_obj_align(s->ball, LV_ALIGN_TOP_MID, cx - UI_SCREEN / 2, 308);
    set_hidden(s->ball, true);
}

static void build_single(lv_obj_t *scr)
{
    single_view_t *v = &s_ui.single;
    v->root = lv_obj_create(scr);
    lv_obj_remove_style_all(v->root);
    lv_obj_set_size(v->root, UI_SCREEN, TICKER_Y);
    lv_obj_remove_flag(v->root, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    build_single_side(&v->away, v->root, COL_AWAY_X);
    build_single_side(&v->home, v->root, COL_HOME_X);
    v->at = mk_label(v->root, s_ui.fonts.big, UI_MUTED);
    lv_label_set_text(v->at, "@");
    lv_obj_align(v->at, LV_ALIGN_TOP_MID, 0, 238);
    v->down = mk_label(v->root, s_ui.fonts.ticker, COLOR_DOWN);
    lv_obj_align(v->down, LV_ALIGN_TOP_MID, 0, 344);
    set_hidden(v->root, true);
}

static void build_cell(grid_cell_t *c, lv_obj_t *scr)
{
    c->box = mk_box(scr, 100, 40, COLOR_CELL, 12);
    lv_obj_set_style_clip_corner(c->box, true, 0);
    c->away_bar = mk_box(c->box, 6, 40, 0x334155, 0);
    lv_obj_align(c->away_bar, LV_ALIGN_LEFT_MID, 0, 0);
    c->home_bar = mk_box(c->box, 6, 40, 0x334155, 0);
    lv_obj_align(c->home_bar, LV_ALIGN_RIGHT_MID, 0, 0);
    c->away_abbr = mk_label(c->box, s_ui.grid_abbr, UI_TEXT);
    c->home_abbr = mk_label(c->box, s_ui.grid_abbr, UI_TEXT);
    c->away_score = mk_label(c->box, s_ui.grid_score, UI_TEXT);
    c->home_score = mk_label(c->box, s_ui.grid_score, UI_TEXT);
    c->dash = mk_label(c->box, s_ui.grid_abbr, UI_MUTED);
    lv_label_set_text(c->dash, "-");
    set_hidden(c->box, true);
}

static bool create_fonts(void)
{
    ui_fonts_t *f = &s_ui.fonts;
    f->huge = mk_font(true, 84, 24);
    f->xl = mk_font(true, 44, 48);
    f->big = mk_font(true, 34, 48);
    f->mid = mk_font(true, 24, 64);
    f->ticker = mk_font(false, 22, 128);
    f->small = mk_font(false, 16, 96);
    s_ui.grid_abbr = mk_font(true, 20, 64);
    s_ui.grid_score = mk_font(true, 28, 32);
    return f->huge && f->xl && f->big && f->mid && f->ticker && f->small && s_ui.grid_abbr &&
           s_ui.grid_score;
}

static void build_ui(void)
{
    lv_obj_t *scr = lv_screen_active();
    lv_obj_set_style_bg_color(scr, lv_color_hex(UI_BG), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    const ui_fonts_t *f = &s_ui.fonts;

    /* Not clickable: presses fall through to the screen's long-press handler. */
    s_ui.content = lv_obj_create(scr);
    lv_obj_remove_style_all(s_ui.content);
    lv_obj_set_size(s_ui.content, UI_SCREEN, UI_SCREEN);
    lv_obj_remove_flag(s_ui.content, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t *root = s_ui.content;

    s_ui.title = mk_label(root, f->mid, UI_TEXT);
    lv_obj_align(s_ui.title, LV_ALIGN_TOP_MID, 0, 30);
    s_ui.subtitle = mk_label(root, f->small, UI_MUTED);
    lv_obj_align(s_ui.subtitle, LV_ALIGN_TOP_MID, 0, 62);

    build_single(root);
    for (int i = 0; i < FEED_MAX_GAMES; i++) {
        build_cell(&s_ui.cells[i], root);
    }
    s_ui.message = mk_label(root, f->mid, UI_MUTED);
    lv_obj_set_style_text_align(s_ui.message, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(s_ui.message, LV_ALIGN_CENTER, 0, -10);

    lv_obj_t *band = mk_box(root, UI_SCREEN, TICKER_H, COLOR_TICKER, 0);
    lv_obj_set_pos(band, 0, TICKER_Y);
    s_ui.ticker_label = mk_label(band, f->ticker, UI_TEXT);
    lv_label_set_long_mode(s_ui.ticker_label, LV_LABEL_LONG_MODE_CLIP);
    lv_obj_set_width(s_ui.ticker_label, LV_SIZE_CONTENT);
    lv_obj_align(s_ui.ticker_label, LV_ALIGN_LEFT_MID, UI_SCREEN, 0);

    lv_obj_add_flag(scr, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(scr, on_long_press, LV_EVENT_LONG_PRESSED, NULL);
    s_ui.view = VIEW_EMPTY;
    s_ui.layout_key[0] = '\0';
    ui_celebrate_init();
    render();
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
        render();
    }
    bsp_display_unlock();
}

void app_ui_set_board(const feed_scoreboard_t *board)
{
    if (!s_ui.board || !bsp_display_lock(-1)) {
        return;
    }
    memcpy(s_ui.board, board, sizeof(*board));
    render();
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
    if (s_ui.shown_count > 0) {
        const feed_game_t *g = &s_ui.board->games[s_ui.shown[0]];
        out->team = g->away;
        out->opponent = g->home;
        snprintf(out->scorer, sizeof(out->scorer), "Preview");
        snprintf(out->text, sizeof(out->text), "%s %d - %s %d", g->away.abbr, g->away.score,
                 g->home.abbr, g->home.score);
    } else {
        out->team = (feed_team_t) {
            .abbr = "NFL", .name = "Touchdown", .color = 0x013369, .alt_color = 0xd50a0a
        };
        out->opponent = out->team;
        snprintf(out->scorer, sizeof(out->scorer), "Preview");
        snprintf(out->text, sizeof(out->text), "Preview");
    }
    bsp_display_unlock();
}
