// SPDX-License-Identifier: Apache-2.0
/* Full-screen touchdown celebration on the top layer: team-coloured
 * background, expanding rings, a bouncing "TOUCH DOWN!!" headline, a football
 * flying across and falling confetti. Celebrations queue and play in turn. */
#include <stdio.h>
#include <string.h>

#include "esp_random.h"
#include "ui_priv.h"

#define CELEBRATE_MS 7000
#define FADE_MS 350
#define QUEUE_LEN 4
#define CONFETTI 36
#define RINGS 3
#define RING_MS 1400
#define BALL_MS 1600

static const uint32_t k_confetti_colors[] = {
    0xfacc15, 0xffffff, 0x22c55e, 0x38bdf8, 0xf472b6, 0xfb923c,
};

/* Single owner: the LVGL task (callers hold the display lock). */
static struct {
    lv_obj_t *overlay;
    feed_event_t queue[QUEUE_LEN];
    int head, count;
} s_cel;

static void show_next(void);

static uint32_t rnd(uint32_t lo, uint32_t hi)
{
    return lo + esp_random() % (hi - lo + 1);
}

static void anim_scale(void *obj, int32_t v)
{
    lv_obj_set_style_transform_scale(obj, v, 0);
}

static void anim_opa(void *obj, int32_t v)
{
    lv_obj_set_style_opa(obj, (lv_opa_t)v, 0);
}

static void anim_ring(void *obj, int32_t v)
{
    lv_obj_set_size(obj, v, v);
    lv_obj_center(obj);
    const int32_t opa = 255 - v * 255 / (UI_SCREEN * 3 / 2);
    lv_obj_set_style_border_opa(obj, (lv_opa_t)(opa < 0 ? 0 : opa), 0);
}

static void anim_rotate(void *obj, int32_t v)
{
    lv_obj_set_style_transform_rotation(obj, v, 0);
}

static void start_anim(void *var, lv_anim_exec_xcb_t cb, int32_t from, int32_t to, uint32_t ms,
                       uint32_t delay, uint32_t repeat, bool playback, lv_anim_path_cb_t path)
{
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, var);
    lv_anim_set_exec_cb(&a, cb);
    lv_anim_set_values(&a, from, to);
    lv_anim_set_duration(&a, ms);
    lv_anim_set_delay(&a, delay);
    lv_anim_set_repeat_count(&a, repeat);
    if (playback) {
        lv_anim_set_reverse_duration(&a, ms);
    }
    if (path) {
        lv_anim_set_path_cb(&a, path);
    }
    lv_anim_start(&a);
}

static lv_obj_t *plain(lv_obj_t *parent, int w, int h, uint32_t color)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_size(o, w, h);
    lv_obj_set_style_bg_color(o, lv_color_hex(color), 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    return o;
}

static void add_rings(lv_obj_t *parent, uint32_t color)
{
    for (int i = 0; i < RINGS; i++) {
        lv_obj_t *ring = lv_obj_create(parent);
        lv_obj_remove_style_all(ring);
        lv_obj_set_style_radius(ring, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_border_width(ring, 12, 0);
        lv_obj_set_style_border_color(ring, lv_color_hex(color), 0);
        lv_obj_remove_flag(ring, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
        start_anim(ring, anim_ring, 0, UI_SCREEN * 3 / 2, RING_MS, (uint32_t)i * RING_MS / RINGS,
                   LV_ANIM_REPEAT_INFINITE, false, lv_anim_path_ease_out);
    }
}

static void add_football(lv_obj_t *parent)
{
    lv_obj_t *ball = plain(parent, 110, 62, 0x8b4513);
    lv_obj_set_style_radius(ball, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_width(ball, 3, 0);
    lv_obj_set_style_border_color(ball, lv_color_hex(0x5a2d0c), 0);
    lv_obj_t *lace = plain(ball, 46, 5, 0xffffff);
    lv_obj_center(lace);
    for (int i = 0; i < 4; i++) {
        lv_obj_t *stitch = plain(ball, 4, 16, 0xffffff);
        lv_obj_align(stitch, LV_ALIGN_CENTER, -15 + i * 10, 0);
    }
    lv_obj_set_style_transform_pivot_x(ball, 55, 0);
    lv_obj_set_style_transform_pivot_y(ball, 31, 0);
    lv_obj_set_y(ball, 58);
    start_anim(ball, (lv_anim_exec_xcb_t)lv_obj_set_x, -130, UI_SCREEN + 20, BALL_MS, 300, 2,
               false, lv_anim_path_linear);
    start_anim(ball, anim_rotate, -150, 150, BALL_MS / 2, 300, LV_ANIM_REPEAT_INFINITE, true,
               lv_anim_path_ease_in_out);
}

static void add_confetti(lv_obj_t *parent, const feed_event_t *ev)
{
    for (int i = 0; i < CONFETTI; i++) {
        uint32_t color = k_confetti_colors[i % (sizeof(k_confetti_colors) / sizeof(uint32_t))];
        if (i % 5 == 0) {
            color = ev->team.alt_color;
        }
        lv_obj_t *c = plain(parent, (int)rnd(7, 11), (int)rnd(12, 18), color);
        lv_obj_set_x(c, (int32_t)rnd(20, UI_SCREEN - 30));
        lv_obj_set_style_transform_rotation(c, (int32_t)rnd(0, 900), 0);
        start_anim(c, (lv_anim_exec_xcb_t)lv_obj_set_y, -30, UI_SCREEN + 10, rnd(1800, 3400),
                   rnd(0, 1600), LV_ANIM_REPEAT_INFINITE, false, lv_anim_path_ease_in);
    }
}

static void add_text(lv_obj_t *parent, const feed_event_t *ev, uint32_t fg)
{
    const ui_fonts_t *f = ui_fonts();
    lv_obj_t *head = lv_label_create(parent);
    lv_obj_set_style_text_font(head, f->huge, 0);
    lv_obj_set_style_text_color(head, lv_color_hex(fg), 0);
    lv_obj_set_style_text_align(head, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_line_space(head, -12, 0);
    lv_label_set_text(head, "TOUCH\nDOWN!!");
    lv_obj_align(head, LV_ALIGN_CENTER, 0, -42);
    lv_obj_update_layout(head);
    lv_obj_set_style_transform_pivot_x(head, lv_obj_get_width(head) / 2, 0);
    lv_obj_set_style_transform_pivot_y(head, lv_obj_get_height(head) / 2, 0);
    /* Pop in with an overshoot, then keep pulsing. */
    start_anim(head, anim_scale, 60, 256, 550, 0, 1, false, lv_anim_path_overshoot);
    start_anim(head, anim_scale, 256, 290, 420, 650, LV_ANIM_REPEAT_INFINITE, true,
               lv_anim_path_ease_in_out);

    char name[32];
    snprintf(name, sizeof(name), "%s", ev->team.name);
    for (char *p = name; *p; p++) {
        if (*p >= 'a' && *p <= 'z') {
            *p = (char)(*p - 'a' + 'A');
        }
    }
    lv_obj_t *team = lv_label_create(parent);
    lv_obj_set_style_text_font(team, f->big, 0);
    lv_obj_set_style_text_color(team, lv_color_hex(fg), 0);
    lv_label_set_text(team, name);
    lv_obj_align(team, LV_ALIGN_CENTER, 0, 74);

    /* Who scored: slides up and fades in once the headline has popped. */
    if (ev->scorer[0]) {
        lv_obj_t *who = lv_label_create(parent);
        lv_obj_set_style_text_font(who, f->mid, 0);
        lv_obj_set_style_text_color(who, lv_color_hex(fg), 0);
        lv_label_set_text(who, ev->scorer);
        lv_obj_align(who, LV_ALIGN_CENTER, 0, 114);
        lv_obj_set_style_opa(who, LV_OPA_TRANSP, 0);
        start_anim(who, anim_opa, LV_OPA_TRANSP, LV_OPA_COVER, 400, 700, 1, false, NULL);
        start_anim(who, (lv_anim_exec_xcb_t)lv_obj_set_y, 144, 114, 400, 700, 1, false,
                   lv_anim_path_ease_out);
    }

    lv_obj_t *score = lv_label_create(parent);
    lv_obj_set_style_text_font(score, f->small, 0);
    lv_obj_set_style_text_color(score, lv_color_hex(fg), 0);
    lv_obj_set_style_text_opa(score, LV_OPA_80, 0);
    lv_label_set_text(score, ev->text);
    lv_obj_align(score, LV_ALIGN_CENTER, 0, 148);
}

static void overlay_deleted(lv_anim_t *a)
{
    lv_obj_delete(a->var);
    s_cel.overlay = NULL;
    if (s_cel.count == 0) {
        ui_board_set_hidden(false);
    }
    show_next();
}

static void fade_out(lv_timer_t *t)
{
    lv_obj_t *ov = lv_timer_get_user_data(t);
    if (s_cel.count == 0) {
        ui_board_set_hidden(false); /* revealed as the overlay fades */
    }
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, ov);
    lv_anim_set_exec_cb(&a, anim_opa);
    lv_anim_set_values(&a, LV_OPA_COVER, LV_OPA_TRANSP);
    lv_anim_set_duration(&a, FADE_MS);
    lv_anim_set_completed_cb(&a, overlay_deleted);
    lv_anim_start(&a);
}

static void show(const feed_event_t *ev)
{
    const uint32_t bg = ev->team.color;
    const uint32_t fg = ui_contrast_text(bg);
    /* Nothing of the scoreboard may draw over or show through the overlay. */
    ui_board_set_hidden(true);
    lv_obj_t *ov = plain(lv_layer_top(), UI_SCREEN, UI_SCREEN, bg);
    lv_obj_add_flag(ov, LV_OBJ_FLAG_CLICKABLE); /* swallow touches meanwhile */
    s_cel.overlay = ov;

    add_rings(ov, ev->team.alt_color == bg ? fg : ev->team.alt_color);
    add_confetti(ov, ev);
    add_football(ov);
    add_text(ov, ev, fg);
    start_anim(ov, anim_opa, LV_OPA_TRANSP, LV_OPA_COVER, 200, 0, 1, false, NULL);

    lv_timer_t *t = lv_timer_create(fade_out, CELEBRATE_MS, ov);
    lv_timer_set_repeat_count(t, 1);
}

static void show_next(void)
{
    if (s_cel.overlay || s_cel.count == 0) {
        return;
    }
    const feed_event_t *ev = &s_cel.queue[s_cel.head];
    s_cel.head = (s_cel.head + 1) % QUEUE_LEN;
    s_cel.count--;
    show(ev);
}

void ui_celebrate_init(void)
{
    memset(&s_cel, 0, sizeof(s_cel));
}

void ui_celebrate_queue(const feed_event_t *event)
{
    if (s_cel.count == QUEUE_LEN) {
        return; /* a burst of touchdowns: the ones already queued will play */
    }
    s_cel.queue[(s_cel.head + s_cel.count) % QUEUE_LEN] = *event;
    s_cel.count++;
    show_next();
}
