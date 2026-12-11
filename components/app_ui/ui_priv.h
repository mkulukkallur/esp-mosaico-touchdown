// SPDX-License-Identifier: Apache-2.0
/* Shared between the app_ui source files only. Every function here runs with
 * the BSP display lock held (in the LVGL task or under bsp_display_lock()). */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "feed_model.h"
#include "lvgl.h"

#define UI_SCREEN 480
#define UI_BG 0x0b1220
#define UI_TEXT 0xf1f5f9
#define UI_MUTED 0x94a3b8

typedef struct {
    lv_font_t *huge;   /* celebration headline */
    lv_font_t *big;    /* scores, team name */
    lv_font_t *mid;    /* team abbreviations, header */
    lv_font_t *ticker; /* scrolling plays */
    lv_font_t *small;  /* details */
    lv_font_t *tiny;   /* down & distance */
} ui_fonts_t;

const ui_fonts_t *ui_fonts(void);

/* Celebration overlay (ui_celebrate.c). */
void ui_celebrate_init(void);
void ui_celebrate_queue(const feed_event_t *event);

/* Text colour that reads well on bg (white or near-black). */
uint32_t ui_contrast_text(uint32_t bg);
