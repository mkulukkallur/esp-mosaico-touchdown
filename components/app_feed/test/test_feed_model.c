// SPDX-License-Identifier: Apache-2.0
/* Host test for feed_model.c. Build (from the project directory, after one
 * device build has fetched managed_components):
 *   gcc -std=c11 -Wall -Wextra -Icomponents/app_feed/include
 *       -Imanaged_components/espressif__cjson/cJSON
 *       components/app_feed/test/test_feed_model.c components/app_feed/feed_model.c
 *       managed_components/espressif__cjson/cJSON/cJSON.c -o build/test_feed_model
 *   build/test_feed_model [scoreboard.json]
 * With a file argument it also parses a saved live response and prints it. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "feed_model.h"

static int s_fail;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); s_fail++; } } while (0)

static const char *k_json_template =
    "{\"week\":{\"number\":14},\"events\":[{\"id\":\"401\",\"date\":\"2026-12-11T01:15Z\","
    "\"status\":{\"type\":{\"state\":\"%s\",\"shortDetail\":\"%s\"}},"
    "\"competitions\":[{\"competitors\":["
    "{\"homeAway\":\"home\",\"score\":\"%d\",\"team\":{\"id\":\"17\",\"abbreviation\":\"NE\","
    "\"shortDisplayName\":\"Patriots\",\"color\":\"002a5c\",\"alternateColor\":\"c60c30\"}},"
    "{\"homeAway\":\"away\",\"score\":\"%d\",\"team\":{\"id\":\"16\",\"abbreviation\":\"MIN\","
    "\"shortDisplayName\":\"Vikings\",\"color\":\"4f2683\",\"alternateColor\":\"ffc62f\"}}],"
    "\"situation\":{\"downDistanceText\":\"1st & 10 at NE 25\",\"possession\":\"16\","
    "\"isRedZone\":true,\"lastPlay\":{\"id\":\"%s\",\"text\":\"%s\"}}}]}]}";

static void make(feed_scoreboard_t *b, const char *state, const char *detail, int home, int away,
                 const char *play_id, const char *play)
{
    char json[2048];
    snprintf(json, sizeof(json), k_json_template, state, detail, home, away, play_id, play);
    CHECK(feed_parse(json, b));
}

typedef struct {
    int plays, tds;
    char last_td[8];
    char last_text[400];
} sink_t;

static void sink(const feed_event_t *ev, void *ctx)
{
    sink_t *s = ctx;
    if (ev->kind == FEED_EVENT_TOUCHDOWN) {
        s->tds++;
        snprintf(s->last_td, sizeof(s->last_td), "%s", ev->team.abbr);
    } else {
        s->plays++;
    }
    snprintf(s->last_text, sizeof(s->last_text), "%s", ev->text);
}

static void capture_td(const feed_event_t *ev, void *ctx)
{
    if (ev->kind == FEED_EVENT_TOUCHDOWN) {
        *(feed_event_t *)ctx = *ev;
    }
}

static feed_scoreboard_t a, b;

static void test_parse(void)
{
    make(&a, "in", "13:55 - 2nd", 3, 0, "p1", "K.Cousins pass short right");
    CHECK(a.count == 1 && a.week == 14);
    const feed_game_t *g = &a.games[0];
    CHECK(g->state == FEED_GAME_LIVE);
    CHECK(strcmp(g->home.abbr, "NE") == 0 && g->home.score == 3);
    CHECK(strcmp(g->away.name, "Vikings") == 0 && g->away.color == 0x4f2683);
    CHECK(g->red_zone && strcmp(g->possession, "16") == 0);
    CHECK(g->kickoff == 1796951700); /* 2026-12-11T01:15:00Z */
    CHECK(feed_any_live(&a));
}

static void test_touchdown_and_plays(void)
{
    sink_t s = {0};
    make(&a, "in", "13:55 - 2nd", 3, 0, "p1", "pass short");
    make(&b, "in", "13:20 - 2nd", 3, 6, "p2", "J.Jefferson 12 yd pass TOUCHDOWN");
    CHECK(feed_diff(&a, &b, "", sink, &s) == 2);
    CHECK(s.plays == 1 && s.tds == 1 && strcmp(s.last_td, "MIN") == 0);
    CHECK(strcmp(s.last_text, "MIN 6 - NE 3") == 0);

    /* Extra point and field goal never count; same play is not repeated. */
    memset(&s, 0, sizeof(s));
    make(&a, "in", "13:20 - 2nd", 3, 7, "p2", "x");
    make(&b, "in", "13:20 - 2nd", 6, 7, "p2", "x");
    CHECK(feed_diff(&a, &b, "", sink, &s) == 0);

    /* TD plus PAT inside one poll (+7) is still one touchdown, for home. */
    memset(&s, 0, sizeof(s));
    make(&a, "in", "5:00 - 3rd", 6, 7, "p3", "x");
    make(&b, "in", "4:10 - 3rd", 13, 7, "p4", "kick is good");
    feed_diff(&a, &b, "", sink, &s);
    CHECK(s.tds == 1 && strcmp(s.last_td, "NE") == 0);

    /* Score correction downwards: nothing. */
    memset(&s, 0, sizeof(s));
    feed_diff(&b, &a, "", sink, &s);
    CHECK(s.tds == 0);

    /* Favorite filter. */
    memset(&s, 0, sizeof(s));
    feed_diff(&a, &b, "KC", sink, &s);
    CHECK(s.tds == 0 && s.plays == 0);
    feed_diff(&a, &b, "NE", sink, &s);
    CHECK(s.tds == 1);
}

static void test_kickoff_and_final(void)
{
    sink_t s = {0};
    make(&a, "pre", "12/10 - 8:15 PM EST", 0, 0, "", "");
    make(&b, "in", "15:00 - 1st", 0, 0, "", "");
    feed_diff(&a, &b, "", sink, &s);
    CHECK(s.plays == 1 && strstr(s.last_text, "Kickoff") != NULL);
    CHECK(feed_next_kickoff(&a, 1796951700 - 100) == 1796951700);
    CHECK(feed_next_kickoff(&a, 1796951700 + 7 * 3600) == 0);

    memset(&s, 0, sizeof(s));
    make(&a, "in", "0:05 - 4th", 20, 17, "p9", "kneel");
    make(&b, "post", "Final", 20, 17, "", "");
    feed_diff(&a, &b, "", sink, &s);
    CHECK(s.plays == 1 && strstr(s.last_text, "Game over") != NULL);
    CHECK(!feed_any_live(&b));
}

static void expect_scorer(const char *play, const char *want)
{
    char got[40];
    const bool ok = feed_td_scorer(play, got, sizeof(got));
    if (want ? (!ok || strcmp(got, want) != 0) : ok) {
        printf("FAIL scorer: \"%s\" -> \"%s\" (want \"%s\")\n", play, got, want ? want : "");
        s_fail++;
    }
}

static void test_scorer(void)
{
    expect_scorer("(13:20 - 2nd) (Shotgun) K.Cousins pass short right to J.Jefferson for 12 yards, "
                  "TOUCHDOWN.", "J.Jefferson");
    expect_scorer("(4:02 - 3rd) R.Stevenson left end for 5 yards, TOUCHDOWN.", "R.Stevenson");
    expect_scorer("A.St. Brown right end for 3 yards, TOUCHDOWN.", "A.St. Brown");
    expect_scorer("J.Allen pass deep left INTERCEPTED by C.Gonzalez at NE 40. C.Gonzalez to "
                  "BUF 0 for 60 yards, TOUCHDOWN.", "C.Gonzalez");
    expect_scorer("D.Maye sacked at NE 20 (B.Smith). FUMBLES (B.Smith), RECOVERED by MIN-H.Phillips "
                  "at NE 10. H.Phillips for 10 yards, TOUCHDOWN.", "H.Phillips");
    expect_scorer("J.Jefferson 12 yd pass", NULL);
    expect_scorer(NULL, NULL);

    /* The scorer travels with the touchdown event, also one poll late. */
    make(&a, "in", "13:20 - 2nd", 0, 0, "p1", "x");
    make(&b, "in", "13:00 - 2nd", 0, 7, "p3", "W.Reichard extra point is GOOD");
    snprintf(a.games[0].play, sizeof(a.games[0].play), "%s",
             "K.Cousins pass short right to J.Jefferson for 12 yards, TOUCHDOWN.");
    feed_event_t last = {0};
    feed_diff(&a, &b, "", capture_td, &last);
    CHECK(last.kind == FEED_EVENT_TOUCHDOWN && strcmp(last.scorer, "J.Jefferson") == 0);
}

static void dump_file(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        printf("cannot open %s\n", path);
        s_fail++;
        return;
    }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *buf = malloc((size_t)n + 1);
    size_t got = fread(buf, 1, (size_t)n, f);
    buf[got] = '\0';
    fclose(f);
    CHECK(feed_parse(buf, &a));
    free(buf);
    printf("%s: week %d, %d games\n", path, a.week, a.count);
    for (int i = 0; i < a.count; i++) {
        const feed_game_t *g = &a.games[i];
        printf("  [%d] %-3s %2d @ %-3s %2d  %-22s %s | %s\n", g->state, g->away.abbr, g->away.score,
               g->home.abbr, g->home.score, g->detail, g->down, g->play);
    }
}

int main(int argc, char **argv)
{
    test_parse();
    test_touchdown_and_plays();
    test_kickoff_and_final();
    test_scorer();
    if (argc > 1) {
        dump_file(argv[1]);
    }
    printf(s_fail ? "%d FAILED\n" : "All feed_model tests passed\n", s_fail);
    return s_fail ? 1 : 0;
}
