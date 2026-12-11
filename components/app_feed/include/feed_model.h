// SPDX-License-Identifier: Apache-2.0
/* Scoreboard model: parse ESPN's public NFL scoreboard JSON and turn the
 * difference between two snapshots into ticker plays and touchdowns.
 * Pure C + cJSON, no ESP-IDF dependencies, so it also builds on the host. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define FEED_MAX_GAMES 16
#define FEED_TD_MIN_POINTS 6 /* a score jump of 6+ between polls is a touchdown */

typedef enum {
    FEED_GAME_PRE,
    FEED_GAME_LIVE,
    FEED_GAME_FINAL,
} feed_game_state_t;

typedef struct {
    char id[8];
    char abbr[6];       /* "MIN" */
    char name[24];      /* "Vikings" */
    uint32_t color;     /* 0xRRGGBB */
    uint32_t alt_color; /* 0xRRGGBB */
    int score;
} feed_team_t;

typedef struct {
    char id[16];
    feed_game_state_t state;
    int64_t kickoff;     /* UTC seconds since the epoch, 0 if unknown */
    char detail[40];     /* "13:55 - 2nd", "Halftime", "Final", "12/13 - 1:00 PM EST" */
    char down[40];       /* "2nd & 9 at NE 27", empty when not live */
    bool red_zone;
    char possession[8];  /* team id with the ball, empty if none */
    feed_team_t away;
    feed_team_t home;
    char play_id[24];
    char play[256];      /* latest play description, UTF-8 */
} feed_game_t;

typedef struct {
    int week;
    int count;
    feed_game_t games[FEED_MAX_GAMES];
} feed_scoreboard_t;

typedef enum {
    FEED_EVENT_PLAY,      /* a line for the ticker */
    FEED_EVENT_TOUCHDOWN, /* team scored a touchdown */
} feed_event_kind_t;

typedef struct {
    feed_event_kind_t kind;
    char text[360];       /* ticker line (PLAY) or score line (TOUCHDOWN), UTF-8 */
    feed_team_t team;     /* TOUCHDOWN: the scoring team (score after the play) */
    feed_team_t opponent; /* TOUCHDOWN: the other team */
    char scorer[40];      /* TOUCHDOWN: player who scored ("J.Jefferson"), or empty */
} feed_event_t;

typedef void (*feed_event_fn)(const feed_event_t *event, void *ctx);

/* Parse a scoreboard response (NUL-terminated). Games beyond FEED_MAX_GAMES
 * are dropped. Returns false if the JSON has no "events" array. */
bool feed_parse(const char *json, feed_scoreboard_t *out);

/* Report what changed from prev to cur through fn, in game order. favorite is
 * a team abbreviation ("KC") to follow only that team's game, or NULL/"" for
 * all games. Games missing from prev are treated as new and only baselined.
 * Returns the number of events reported. */
int feed_diff(const feed_scoreboard_t *prev, const feed_scoreboard_t *cur,
              const char *favorite, feed_event_fn fn, void *ctx);

bool feed_any_live(const feed_scoreboard_t *board);

/* Earliest kickoff of a game that has not started and is later than now - 6 h
 * (a delayed start stays relevant), or 0 if none. */
int64_t feed_next_kickoff(const feed_scoreboard_t *board, int64_t now);

/* Extract the player who scored from a touchdown play description (ESPN
 * play-by-play style). Returns false and leaves out empty when none is found. */
bool feed_td_scorer(const char *play, char *out, size_t n);

/* True if the game involves the favorite team (always true when unset). */
bool feed_game_followed(const feed_game_t *game, const char *favorite);

#ifdef __cplusplus
}
#endif
