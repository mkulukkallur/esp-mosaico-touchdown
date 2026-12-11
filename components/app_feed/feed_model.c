// SPDX-License-Identifier: Apache-2.0
#include "feed_model.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"

#define SECONDS_PER_DAY 86400
#define KICKOFF_GRACE_S (6 * 3600)

static const char *str_at(const cJSON *obj, const char *key)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(obj, key);
    return cJSON_IsString(v) && v->valuestring ? v->valuestring : "";
}

static int int_at(const cJSON *obj, const char *key)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (cJSON_IsNumber(v)) {
        return v->valueint;
    }
    if (cJSON_IsString(v) && v->valuestring) {
        return atoi(v->valuestring);
    }
    return 0;
}

static void copy(char *dst, size_t n, const char *src)
{
    snprintf(dst, n, "%s", src ? src : "");
}

static uint32_t hex_color(const char *s, uint32_t fallback)
{
    if (!s || strlen(s) != 6) {
        return fallback;
    }
    char *end = NULL;
    unsigned long v = strtoul(s, &end, 16);
    return (end && *end == '\0') ? (uint32_t)v : fallback;
}

/* Days since 1970-01-01 for a proleptic Gregorian date (Howard Hinnant). */
static int64_t days_from_civil(int y, int m, int d)
{
    y -= m <= 2;
    const int era = (y >= 0 ? y : y - 399) / 400;
    const int yoe = y - era * 400;
    const int doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return (int64_t)era * 146097 + doe - 719468;
}

/* "2026-12-11T01:15Z" or "2026-12-11T01:15:00Z" (always UTC in this feed). */
static int64_t parse_iso_utc(const char *s)
{
    int y, mo, d, h, mi, sec = 0;
    if (sscanf(s, "%d-%d-%dT%d:%d:%d", &y, &mo, &d, &h, &mi, &sec) < 5) {
        return 0;
    }
    return days_from_civil(y, mo, d) * SECONDS_PER_DAY + h * 3600 + mi * 60 + sec;
}

static void parse_team(const cJSON *competitor, feed_team_t *t)
{
    const cJSON *team = cJSON_GetObjectItemCaseSensitive(competitor, "team");
    copy(t->id, sizeof(t->id), str_at(team, "id"));
    copy(t->abbr, sizeof(t->abbr), str_at(team, "abbreviation"));
    const char *name = str_at(team, "shortDisplayName");
    copy(t->name, sizeof(t->name), name[0] ? name : str_at(team, "name"));
    t->color = hex_color(str_at(team, "color"), 0x334155);
    t->alt_color = hex_color(str_at(team, "alternateColor"), 0xffffff);
    t->score = int_at(competitor, "score");
}

static feed_game_state_t parse_state(const char *state)
{
    if (strcmp(state, "in") == 0) {
        return FEED_GAME_LIVE;
    }
    return strcmp(state, "post") == 0 ? FEED_GAME_FINAL : FEED_GAME_PRE;
}

static void parse_situation(const cJSON *sit, feed_game_t *g)
{
    if (!cJSON_IsObject(sit)) {
        return;
    }
    copy(g->down, sizeof(g->down), str_at(sit, "downDistanceText"));
    copy(g->possession, sizeof(g->possession), str_at(sit, "possession"));
    g->red_zone = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(sit, "isRedZone"));
    const cJSON *last = cJSON_GetObjectItemCaseSensitive(sit, "lastPlay");
    if (cJSON_IsObject(last)) {
        copy(g->play_id, sizeof(g->play_id), str_at(last, "id"));
        copy(g->play, sizeof(g->play), str_at(last, "text"));
    }
}

static bool parse_game(const cJSON *event, feed_game_t *g)
{
    memset(g, 0, sizeof(*g));
    copy(g->id, sizeof(g->id), str_at(event, "id"));
    g->kickoff = parse_iso_utc(str_at(event, "date"));
    const cJSON *status = cJSON_GetObjectItemCaseSensitive(event, "status");
    const cJSON *type = cJSON_GetObjectItemCaseSensitive(status, "type");
    g->state = parse_state(str_at(type, "state"));
    copy(g->detail, sizeof(g->detail), str_at(type, "shortDetail"));

    const cJSON *comps = cJSON_GetObjectItemCaseSensitive(event, "competitions");
    const cJSON *comp = cJSON_GetArrayItem(comps, 0);
    const cJSON *competitors = cJSON_GetObjectItemCaseSensitive(comp, "competitors");
    bool have_home = false, have_away = false;
    const cJSON *c;
    cJSON_ArrayForEach(c, competitors) {
        if (strcmp(str_at(c, "homeAway"), "home") == 0) {
            parse_team(c, &g->home);
            have_home = true;
        } else {
            parse_team(c, &g->away);
            have_away = true;
        }
    }
    if (g->state == FEED_GAME_LIVE) {
        parse_situation(cJSON_GetObjectItemCaseSensitive(comp, "situation"), g);
    }
    return g->id[0] && have_home && have_away;
}

bool feed_parse(const char *json, feed_scoreboard_t *out)
{
    memset(out, 0, sizeof(*out));
    cJSON *root = cJSON_Parse(json);
    if (!root) {
        return false;
    }
    const cJSON *events = cJSON_GetObjectItemCaseSensitive(root, "events");
    bool ok = cJSON_IsArray(events);
    out->week = int_at(cJSON_GetObjectItemCaseSensitive(root, "week"), "number");
    const cJSON *ev;
    cJSON_ArrayForEach(ev, events) {
        if (out->count >= FEED_MAX_GAMES) {
            break;
        }
        if (parse_game(ev, &out->games[out->count])) {
            out->count++;
        }
    }
    cJSON_Delete(root);
    return ok;
}

static const feed_game_t *find_game(const feed_scoreboard_t *board, const char *id)
{
    for (int i = 0; i < board->count; i++) {
        if (strcmp(board->games[i].id, id) == 0) {
            return &board->games[i];
        }
    }
    return NULL;
}

bool feed_game_followed(const feed_game_t *game, const char *favorite)
{
    if (!favorite || !favorite[0]) {
        return true;
    }
    return strcmp(game->away.abbr, favorite) == 0 || strcmp(game->home.abbr, favorite) == 0;
}

static void emit_play(const feed_game_t *g, const char *what, feed_event_fn fn, void *ctx)
{
    feed_event_t ev = {.kind = FEED_EVENT_PLAY};
    snprintf(ev.text, sizeof(ev.text), "%s %d - %s %d  \xC2\xB7  %s  \xC2\xB7  %s",
             g->away.abbr, g->away.score, g->home.abbr, g->home.score, g->detail, what);
    fn(&ev, ctx);
}

/* Case-insensitive strstr for ASCII. */
static const char *find_ci(const char *hay, const char *needle)
{
    const size_t n = strlen(needle);
    for (; *hay; hay++) {
        size_t i = 0;
        while (i < n && hay[i] && tolower((unsigned char)hay[i]) == tolower((unsigned char)needle[i])) {
            i++;
        }
        if (i == n) {
            return hay;
        }
    }
    return NULL;
}

/* Copy a player name starting at s: "J.Jefferson", "A.St. Brown", "MIN-H.Smith"
 * (team prefix dropped). Stops at a space not followed by a capitalised
 * name part, or at ',', '(', ';'. */
static bool copy_name(const char *s, char *out, size_t n)
{
    while (*s == ' ') {
        s++;
    }
    const char *dash = strchr(s, '-');
    const char *space = strchr(s, ' ');
    if (dash && (!space || dash < space) && dash - s <= 3) {
        s = dash + 1; /* "MIN-H.Smith" */
    }
    size_t len = 0;
    while (s[len] && s[len] != ',' && s[len] != '(' && s[len] != ';') {
        if (s[len] == ' ') {
            /* Continue only across "St. Brown"-style name parts. */
            const bool prev_dot = len > 0 && s[len - 1] == '.';
            const bool next_cap = isupper((unsigned char)s[len + 1]) && s[len + 1] != 0;
            const bool next_word_name = next_cap && !isupper((unsigned char)s[len + 2]);
            if (!(prev_dot && next_word_name && len < 6)) {
                break;
            }
        }
        len++;
    }
    while (len > 0 && (s[len - 1] == '.' || s[len - 1] == ' ')) {
        len--;
    }
    /* A name has an initial and a dot ("J.Jefferson"); "MIN 25" is a yard line. */
    if (len < 3 || !memchr(s, '.', len) || len >= n) {
        return false;
    }
    memcpy(out, s, len);
    out[len] = '\0';
    return true;
}

bool feed_td_scorer(const char *play, char *out, size_t n)
{
    out[0] = '\0';
    if (!play || !find_ci(play, "touchdown")) {
        return false;
    }
    /* Skip leading "(13:55 - 2nd)" / "(Shotgun)" groups. */
    const char *s = play;
    while (*s == ' ' || *s == '(') {
        if (*s == '(') {
            const char *close = strchr(s, ')');
            if (!close) {
                break;
            }
            s = close + 1;
        } else {
            s++;
        }
    }
    const char *p;
    /* Turnover returned for a score: the defender who recovered/intercepted. */
    if ((p = find_ci(s, "intercepted by ")) != NULL) {
        return copy_name(p + 15, out, n);
    }
    if ((p = find_ci(s, "recovered by ")) != NULL) {
        return copy_name(p + 13, out, n);
    }
    /* Pass: the receiver after "to". */
    if ((p = find_ci(s, " pass ")) != NULL && (p = find_ci(p, " to ")) != NULL &&
            copy_name(p + 4, out, n)) {
        return true;
    }
    /* Run, return or anything else: the player who opens the description. */
    return copy_name(s, out, n);
}

static void emit_touchdown(const feed_game_t *g, const feed_game_t *p, bool home,
                           feed_event_fn fn, void *ctx)
{
    feed_event_t ev = {.kind = FEED_EVENT_TOUCHDOWN};
    ev.team = home ? g->home : g->away;
    ev.opponent = home ? g->away : g->home;
    /* The scoring play is the latest one, or the previous if the extra point
     * already followed it. */
    if (!feed_td_scorer(g->play, ev.scorer, sizeof(ev.scorer))) {
        feed_td_scorer(p->play, ev.scorer, sizeof(ev.scorer));
    }
    snprintf(ev.text, sizeof(ev.text), "%s %d - %s %d", g->away.abbr, g->away.score,
             g->home.abbr, g->home.score);
    fn(&ev, ctx);
}

int feed_diff(const feed_scoreboard_t *prev, const feed_scoreboard_t *cur,
              const char *favorite, feed_event_fn fn, void *ctx)
{
    int n = 0;
    for (int i = 0; i < cur->count; i++) {
        const feed_game_t *g = &cur->games[i];
        const feed_game_t *p = find_game(prev, g->id);
        if (!p || !feed_game_followed(g, favorite)) {
            continue;
        }
        if (p->state == FEED_GAME_PRE && g->state == FEED_GAME_LIVE) {
            char line[64];
            snprintf(line, sizeof(line), "Kickoff: %s @ %s", g->away.abbr, g->home.abbr);
            emit_play(g, line, fn, ctx);
            n++;
        }
        if (g->play_id[0] && g->play[0] && strcmp(g->play_id, p->play_id) != 0) {
            emit_play(g, g->play, fn, ctx);
            n++;
        }
        if (g->away.score - p->away.score >= FEED_TD_MIN_POINTS) {
            emit_touchdown(g, p, false, fn, ctx);
            n++;
        }
        if (g->home.score - p->home.score >= FEED_TD_MIN_POINTS) {
            emit_touchdown(g, p, true, fn, ctx);
            n++;
        }
        if (p->state != FEED_GAME_FINAL && g->state == FEED_GAME_FINAL) {
            emit_play(g, "Game over", fn, ctx);
            n++;
        }
    }
    return n;
}

bool feed_any_live(const feed_scoreboard_t *board)
{
    for (int i = 0; i < board->count; i++) {
        if (board->games[i].state == FEED_GAME_LIVE) {
            return true;
        }
    }
    return false;
}

int64_t feed_next_kickoff(const feed_scoreboard_t *board, int64_t now)
{
    int64_t best = 0;
    for (int i = 0; i < board->count; i++) {
        const feed_game_t *g = &board->games[i];
        if (g->state != FEED_GAME_PRE || g->kickoff == 0 || g->kickoff < now - KICKOFF_GRACE_S) {
            continue;
        }
        if (best == 0 || g->kickoff < best) {
            best = g->kickoff;
        }
    }
    return best;
}
