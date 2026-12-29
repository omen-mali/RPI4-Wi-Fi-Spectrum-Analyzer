/**
 * @file test_channel_analyzer.c
 * @brief Scoring and recommendation (channel_analyzer_analyze()).
 */

#include "channel_analyzer.h"
#include "events.h"
#include "log_capture.h"
#include "regdomain.h"
#include "scan_parse.h"
#include "score_model.h"
#include "test.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/** Append one AP to a scan buffer. */
static void add_ap(scan_buffer_t *s, uint8_t ch, uint16_t freq, int8_t dbm,
                   wifi_band_t band)
{
    scan_result_t *e = &s->entries[s->count++];
    memset(e, 0, sizeof(*e));
    /* Each AP in its own block of 16, so none looks like another's radio. */
    snprintf(e->bssid, sizeof(e->bssid), "02:00:00:00:%02x:%02x",
             (unsigned)(s->count >> 4), (unsigned)((s->count & 0xf) << 4));
    snprintf(e->ssid, sizeof(e->ssid), "net-%02u", (unsigned)s->count);
    e->channel    = ch;
    e->freq_mhz   = freq;
    e->signal_dbm = dbm;
    e->band       = band;
}

/** Append @p n APs, each its own radio. */
static void add_aps(scan_buffer_t *s, int n, uint8_t ch, uint16_t freq, int8_t dbm,
                    wifi_band_t band)
{
    for (int i = 0; i < n; i++) {
        add_ap(s, ch, freq, dbm, band);
    }
}

static void add_wide_ap(scan_buffer_t *s, uint8_t ch, uint16_t freq, int8_t dbm,
                        uint16_t width, uint16_t center)
{
    add_ap(s, ch, freq, dbm, scan_freq_to_band(freq));
    s->entries[s->count - 1].ies.width_mhz  = width;
    s->entries[s->count - 1].ies.center_mhz = center;
}

/** Index of a channel in r->channels, or -1. */
static int find_channel(const analysis_result_t *r, uint8_t ch)
{
    for (size_t i = 0; i < r->channel_count; i++) {
        if (r->channels[i].channel_number == ch) {
            return (int)i;
        }
    }
    return -1;
}

/** Channel @p ch of @p r. A failed check and a zeroed metric if @p r lacks it. */
static const channel_metric_t *metric(const analysis_result_t *r, uint8_t ch)
{
    static const channel_metric_t none;
    int idx = find_channel(r, ch);

    CHECK(idx >= 0);
    return idx >= 0 ? &r->channels[idx] : &none;
}

/** The load as one numerator over 2 * SCORE_SPAN. */
static long load_n(const channel_metric_t *m)
{
    return 2L * (long)(m->same_n + m->cover_n) + 3L * (long)m->overlap_n;
}

static void analyze_ca(const scan_buffer_t *s, analysis_result_t *r)
{
    channel_analyzer_analyze(regdomain_lookup("CA", NULL), s, r);
}

/** Sum of ap_count over every channel in r. */
static long total_aps(const analysis_result_t *r)
{
    long aps = 0;
    for (size_t i = 0; i < r->channel_count; i++) {
        aps += r->channels[i].ap_count;
    }
    return aps;
}

/*
 * The same 8 APs as tests/fixtures/scan/basic.txt, in the same order.
 * Keep the two in step.
 */
static void build_basic_scan(scan_buffer_t *s)
{
    memset(s, 0, sizeof(*s));
    add_ap(s, 1,   2412, -45, BAND_2_4_GHZ);
    add_ap(s, 1,   2412, -70, BAND_2_4_GHZ);
    add_ap(s, 6,   2437, -50, BAND_2_4_GHZ);
    add_ap(s, 6,   2437, -60, BAND_2_4_GHZ);
    add_ap(s, 6,   2437, -80, BAND_2_4_GHZ);
    add_ap(s, 11,  2462, -65, BAND_2_4_GHZ);
    add_ap(s, 36,  5180, -55, BAND_5_GHZ);
    add_ap(s, 149, 5745, -72, BAND_5_GHZ);
}

typedef struct {
    uint8_t  ch;
    int32_t  tenths;
    uint16_t width;
    int      assumed, radar;    /* radar: radar channels may be picked */
    uint8_t  radar_ch;
    int32_t  radar_tenths;
} pick_5_t;

static void check_pick_5(const analysis_result_t *r, pick_5_t want)
{
    CHECK_EQ_INT(r->best_channel_5ghz, want.ch);
    CHECK_EQ_INT(r->best_tenths_5ghz, want.tenths);
    CHECK_EQ_INT(r->width_5ghz, want.width);
    CHECK_EQ_INT(r->width_5ghz_assumed, want.assumed);
    CHECK_EQ_INT(r->radar_5ghz, want.radar);
    CHECK_EQ_INT(r->radar_channel_5ghz, want.radar_ch);
    CHECK_EQ_INT(r->radar_tenths_5ghz, want.radar_tenths);
}

static void test_empty_scan_picks(void)
{
    scan_buffer_t s;
    analysis_result_t r;
    memset(&s, 0, sizeof(s));
    analyze_ca(&s, &r);
    CHECK_EQ_INT(r.best_channel_2_4ghz, 1);
    CHECK_EQ_INT(r.best_tenths_2_4ghz, 1000);
    check_pick_5(&r, (pick_5_t){ 36, 1000, 80, 1, 0, 52, 1000 });
    CHECK_EQ_INT(metric(&r, 165)->wide_tenths, WIDE_NONE);
    CHECK_EQ_INT(metric(&r, 116)->wide_tenths, WIDE_NONE);
}

static void test_best_20mhz_cannot_host(void)
{
    scan_buffer_t s;
    analysis_result_t r;
    memset(&s, 0, sizeof(s));
    add_ap(&s, 44, 5220, -65, BAND_5_GHZ);
    add_ap(&s, 157, 5785, -75, BAND_5_GHZ);
    add_ap(&s, 1, 2412, -85, BAND_2_4_GHZ);
    add_ap(&s, 6, 2437, -85, BAND_2_4_GHZ);
    add_ap(&s, 11, 2462, -85, BAND_2_4_GHZ);
    analyze_ca(&s, &r);
    CHECK_EQ_INT(r.best_channel_2_4ghz, 1);
    CHECK_EQ_INT(r.best_tenths_2_4ghz, 894);
    CHECK_EQ_INT(metric(&r, 3)->score_tenths, 933);
    check_pick_5(&r, (pick_5_t){ 149, 737, 80, 1, 0, 52, 1000 });
    CHECK_EQ_INT(metric(&r, 165)->score_tenths, 1000);
    CHECK_EQ_INT(metric(&r, 165)->wide_tenths, WIDE_NONE);
}

static void test_neighbours_secondary_passed_over(void)
{
    static const struct { uint8_t ch; int32_t tenths; } want[] = {
        { 36, 689 }, { 40, 750 }, { 44, 677 }, { 48, 750 },
    };
    scan_buffer_t s;
    analysis_result_t r;
    memset(&s, 0, sizeof(s));
    add_wide_ap(&s, 36, 5180, -85, 80, 5210);
    add_wide_ap(&s, 44, 5220, -70, 80, 5210);
    add_ap(&s, 157, 5785, -50, BAND_5_GHZ);
    analyze_ca(&s, &r);
    check_pick_5(&r, (pick_5_t){ 36, 677, 80, 1, 0, 52, 1000 });
    for (size_t i = 0; i < sizeof(want) / sizeof(want[0]); i++) {
        CHECK_EQ_INT(metric(&r, want[i].ch)->score_tenths, want[i].tenths);
        CHECK_EQ_INT(metric(&r, want[i].ch)->wide_tenths, 677);
    }
}

static void test_one_wide_neighbour_picks_44(void)
{
    scan_buffer_t s;
    analysis_result_t r;
    memset(&s, 0, sizeof(s));
    add_wide_ap(&s, 36, 5180, -70, 80, 5210);
    add_ap(&s, 157, 5785, -50, BAND_5_GHZ);
    analyze_ca(&s, &r);
    check_pick_5(&r, (pick_5_t){ 44, 677, 80, 1, 0, 52, 1000 });
    CHECK_EQ_INT(metric(&r, 36)->score_tenths, 677);
    for (uint8_t ch = 40; ch <= 48; ch += 4) {
        CHECK_EQ_INT(metric(&r, ch)->score_tenths, 750);
    }
}

#define ROUTER "02:00:00:00:0a:10"

/** An entry of the connected router, BSSID ROUTER with its last digit set to @p last. */
static void add_router_ap(scan_buffer_t *s, char last, uint16_t freq, int8_t dbm,
                          uint16_t width, uint16_t center)
{
    add_wide_ap(s, scan_freq_to_channel(freq), freq, dbm, width, center);
    snprintf(s->entries[s->count - 1].bssid, BSSID_STR_LEN, "02:00:00:00:0a:1%c", last);
}

static void connect_to(scan_buffer_t *s, const char *bssid, uint16_t freq);

static void build_radar_beside(scan_buffer_t *s)
{
    memset(s, 0, sizeof(*s));
    connect_to(s, ROUTER, 5745);
    add_router_ap(s, '0', 5745, -45, 80, 5775);
    add_ap(s, 36, 5180, -70, BAND_5_GHZ);
    add_ap(s, 52, 5260, -60, BAND_5_GHZ);
    add_ap(s, 157, 5785, -65, BAND_5_GHZ);
}

static void build_router_on_radar(scan_buffer_t *s)
{
    memset(s, 0, sizeof(*s));
    connect_to(s, ROUTER, 5260);
    add_router_ap(s, '0', 5260, -45, 80, 5290);
    add_ap(s, 36, 5180, -60, BAND_5_GHZ);
    add_ap(s, 157, 5785, -60, BAND_5_GHZ);
}

static void build_router_at_40(scan_buffer_t *s, int with_5ghz)
{
    memset(s, 0, sizeof(*s));
    connect_to(s, ROUTER, 2437);
    add_router_ap(s, '0', 2437, -40, 0, 0);
    if (with_5ghz) {
        add_router_ap(s, '1', 5180, -50, 40, 5190);
    }
    add_ap(s, 40, 5200, -60, BAND_5_GHZ);
}

static void test_radar_pick_beside_the_pick(void)
{
    scan_buffer_t s;
    analysis_result_t r;
    build_radar_beside(&s);
    analyze_ca(&s, &r);
    check_pick_5(&r, (pick_5_t){ 40, 677, 80, 0, 0, 100, 1000 });
}

static void test_router_on_radar_may_stay(void)
{
    scan_buffer_t s;
    analysis_result_t r;
    build_router_on_radar(&s);
    analyze_ca(&s, &r);
    check_pick_5(&r, (pick_5_t){ 52, 1000, 80, 0, 1, 52, 1000 });
}

static void test_router_at_40mhz(void)
{
    scan_buffer_t s;
    analysis_result_t r;
    build_router_at_40(&s, 1);
    analyze_ca(&s, &r);
    check_pick_5(&r, (pick_5_t){ 44, 1000, 40, 0, 0, 52, 1000 });
    CHECK_EQ_INT(metric(&r, 36)->wide_tenths, 583);
    CHECK_EQ_INT(metric(&r, 40)->wide_tenths, 583);
}

static void test_router_at_20mhz(void)
{
    scan_buffer_t s;
    analysis_result_t r;
    memset(&s, 0, sizeof(s));
    connect_to(&s, ROUTER, 5745);
    add_router_ap(&s, '0', 5745, -45, 20, 5745);
    add_ap(&s, 44, 5220, -60, BAND_5_GHZ);
    analyze_ca(&s, &r);
    check_pick_5(&r, (pick_5_t){ 36, 1000, 20, 0, 0, 52, 1000 });
    CHECK_EQ_INT(metric(&r, 165)->wide_tenths, 1000);
}

static void test_router_at_160mhz(void)
{
    scan_buffer_t s;
    analysis_result_t r;
    memset(&s, 0, sizeof(s));
    connect_to(&s, ROUTER, 5180);
    add_router_ap(&s, '0', 5180, -45, 160, 5250);
    add_ap(&s, 44, 5220, -60, BAND_5_GHZ);
    analyze_ca(&s, &r);
    check_pick_5(&r, (pick_5_t){ 36, 583, 160, 0, 1, 36, 583 });
    CHECK_EQ_INT(metric(&r, 100)->wide_tenths, WIDE_NONE);
    CHECK_EQ_INT(metric(&r, 149)->wide_tenths, WIDE_NONE);
    CHECK_EQ_INT(metric(&r, 132)->wide_tenths, WIDE_NONE);
}

static void test_router_at_160mhz_lowest_is_the_last(void)
{
    scan_buffer_t s;
    analysis_result_t r;
    memset(&s, 0, sizeof(s));
    connect_to(&s, ROUTER, 5180);
    add_router_ap(&s, '0', 5180, -45, 160, 5250);
    add_ap(&s, 64, 5320, -60, BAND_5_GHZ);
    analyze_ca(&s, &r);
    check_pick_5(&r, (pick_5_t){ 36, 583, 160, 0, 1, 36, 583 });
}

static void test_weak_neighbour_marks_its_secondary(void)
{
    scan_buffer_t s;
    analysis_result_t r;
    memset(&s, 0, sizeof(s));
    add_wide_ap(&s, 40, 5200, -90, 40, 5190);
    analyze_ca(&s, &r);
    CHECK_EQ_INT(metric(&r, 36)->score_tenths, 1000);
    check_pick_5(&r, (pick_5_t){ 40, 1000, 80, 1, 0, 52, 1000 });
}

static void test_only_a_wide_neighbour_marks_a_secondary(void)
{
    scan_buffer_t s;
    analysis_result_t r;
    memset(&s, 0, sizeof(s));
    add_wide_ap(&s, 40, 5200, -90, 20, 5200);
    analyze_ca(&s, &r);
    check_pick_5(&r, (pick_5_t){ 36, 1000, 80, 1, 0, 52, 1000 });

    s.entries[0].ies.width_mhz  = 160;
    s.entries[0].ies.center_mhz = 5250;
    analyze_ca(&s, &r);
    check_pick_5(&r, (pick_5_t){ 40, 1000, 80, 1, 0, 52, 1000 });
}

static void test_router_seen_then_unseen(void)
{
    scan_buffer_t s;
    analysis_result_t r;
    build_router_at_40(&s, 1);
    analyze_ca(&s, &r);
    check_pick_5(&r, (pick_5_t){ 44, 1000, 40, 0, 0, 52, 1000 });
    build_router_at_40(&s, 0);
    analyze_ca(&s, &r);
    check_pick_5(&r, (pick_5_t){ 149, 1000, 80, 1, 0, 52, 1000 });
}

static void test_scores_ignore_pick_rules(void)
{
    scan_buffer_t s;
    analysis_result_t r;
    memset(&s, 0, sizeof(s));
    analyze_ca(&s, &r);

    CHECK_EQ_INT(metric(&r, 3)->score_tenths, 1000);
    CHECK_EQ_INT(metric(&r, 3)->pick_rule, PICK_RULE_NOT_1_6_11);
    CHECK_EQ_INT(metric(&r, 52)->score_tenths, 1000);
    CHECK_EQ_INT(metric(&r, 52)->pick_rule, PICK_RULE_RADAR);
    CHECK_EQ_INT(metric(&r, 36)->pick_rule, PICK_RULE_NONE);
    CHECK_EQ_INT(r.best_channel_2_4ghz, 1);
    CHECK_EQ_INT(r.best_channel_5ghz, 36);
}

static void test_five_radios_on_36(void)
{
    scan_buffer_t s;
    analysis_result_t r;
    memset(&s, 0, sizeof(s));
    add_aps(&s, 5, 36, 5180, -60, BAND_5_GHZ);
    analyze_ca(&s, &r);
    CHECK_EQ_INT(metric(&r, 36)->score_tenths, 219);
    CHECK_EQ_INT(metric(&r, 36)->same_radios, 5);
    CHECK_EQ_INT(metric(&r, 36)->same_n, 150);
}

static void test_adjacent_5ghz_tail(void)
{
    scan_buffer_t s;
    analysis_result_t r;
    memset(&s, 0, sizeof(s));
    add_ap(&s, 40, 5200, -50, BAND_5_GHZ);
    analyze_ca(&s, &r);
    CHECK_EQ_INT(metric(&r, 36)->score_tenths, 848);
    CHECK_EQ_INT(metric(&r, 36)->overlap_radios, 1);
    CHECK_EQ_INT(metric(&r, 36)->overlap_n, 5);
}

static void test_wide_neighbour_covers(void)
{
    scan_buffer_t s;
    analysis_result_t r;
    memset(&s, 0, sizeof(s));
    add_wide_ap(&s, 36, 5180, -60, 80, 5210);
    analyze_ca(&s, &r);
    CHECK_EQ_INT(metric(&r, 44)->score_tenths, 636);
    CHECK_EQ_INT(metric(&r, 44)->cover_radios, 1);
    CHECK_EQ_INT(metric(&r, 44)->cover_n, 24);
    CHECK_EQ_INT(metric(&r, 44)->same_radios + metric(&r, 44)->overlap_radios, 0);
}

static void build_tie_across_groups(scan_buffer_t *s)
{
    memset(s, 0, sizeof(*s));
    add_ap(s, 1,  2412, -89, BAND_2_4_GHZ);
    add_ap(s, 2,  2417, -85, BAND_2_4_GHZ);
    add_ap(s, 6,  2437, -83, BAND_2_4_GHZ);
    add_ap(s, 11, 2462, -60, BAND_2_4_GHZ);
}

static void build_off_grid_best(scan_buffer_t *s)
{
    memset(s, 0, sizeof(*s));
    add_ap(s, 1,  2412, -85, BAND_2_4_GHZ);
    add_ap(s, 6,  2437, -85, BAND_2_4_GHZ);
    add_ap(s, 11, 2462, -85, BAND_2_4_GHZ);
}

static void test_tie_across_groups(void)
{
    scan_buffer_t s;
    analysis_result_t r;
    build_tie_across_groups(&s);
    analyze_ca(&s, &r);

    /* Both channels carry a load of 7/30. */
    CHECK_EQ_INT(metric(&r, 1)->same_n, 1);
    CHECK_EQ_INT(metric(&r, 1)->overlap_n, 4);
    CHECK_EQ_INT(metric(&r, 6)->same_n, 7);
    CHECK_EQ_INT(metric(&r, 6)->overlap_n, 0);
    CHECK_EQ_INT(load_n(metric(&r, 1)), 14);
    CHECK_EQ_INT(load_n(metric(&r, 6)), 14);
    CHECK_EQ_INT(metric(&r, 1)->score_tenths, metric(&r, 6)->score_tenths);
    CHECK_EQ_INT(r.best_channel_2_4ghz, 1);
    CHECK_EQ_INT(r.best_tenths_2_4ghz, 857);
}

static void test_off_grid_best_score_is_not_picked(void)
{
    scan_buffer_t s;
    analysis_result_t r;
    build_off_grid_best(&s);
    analyze_ca(&s, &r);

    CHECK_EQ_INT(metric(&r, 3)->score_tenths, 933);
    CHECK_EQ_INT(r.best_channel_2_4ghz, 1);
    CHECK_EQ_INT(r.best_tenths_2_4ghz, 894);
}

static void test_radar_best_score_is_not_picked(void)
{
    static const struct { uint8_t ch; uint16_t freq; } aps[] = {
        { 36, 5180 }, { 40, 5200 }, { 44, 5220 }, { 48, 5240 }, { 149, 5745 },
        { 153, 5765 }, { 157, 5785 }, { 161, 5805 }, { 165, 5825 },
    };
    scan_buffer_t s;
    analysis_result_t r;
    memset(&s, 0, sizeof(s));
    for (size_t i = 0; i < sizeof(aps) / sizeof(aps[0]); i++) {
        add_ap(&s, aps[i].ch, aps[i].freq, -60, BAND_5_GHZ);
    }
    analyze_ca(&s, &r);

    CHECK_EQ_INT(metric(&r, 52)->score_tenths, 1000);
    CHECK_EQ_INT(r.best_channel_5ghz, 36);
    CHECK_EQ_INT(r.best_tenths_5ghz, 583);
}

static void reverse_entries(scan_buffer_t *s)
{
    for (size_t i = 0, j = s->count - 1; i < j; i++, j--) {
        scan_result_t t = s->entries[i];
        s->entries[i] = s->entries[j];
        s->entries[j] = t;
    }
}

static void check_same_result(const analysis_result_t *got, const analysis_result_t *want);

static void test_order_independent(void)
{
    void (*const builds[])(scan_buffer_t *) = { build_tie_across_groups, build_off_grid_best };

    for (size_t b = 0; b < sizeof(builds) / sizeof(builds[0]); b++) {
        scan_buffer_t s;
        analysis_result_t fwd, rev;
        builds[b](&s);
        analyze_ca(&s, &fwd);
        reverse_entries(&s);
        analyze_ca(&s, &rev);
        check_same_result(&rev, &fwd);
        CHECK_EQ_INT(rev.best_channel_2_4ghz, 1);
    }
}

static void test_strong_tails_cost_a_clear_channel(void)
{
    scan_buffer_t s;
    analysis_result_t r;
    memset(&s, 0, sizeof(s));
    add_aps(&s, 2, 5, 2432, -40, BAND_2_4_GHZ);
    add_ap(&s, 11, 2462, -60, BAND_2_4_GHZ);
    analyze_ca(&s, &r);
    CHECK_EQ_INT(metric(&r, 1)->score_tenths, 483);
    CHECK_EQ_INT(metric(&r, 1)->overlap_radios, 2);
    CHECK_EQ_INT(metric(&r, 11)->score_tenths, 583);
    CHECK_EQ_INT(r.best_channel_2_4ghz, 11);

    memset(&s, 0, sizeof(s));
    add_ap(&s, 5, 2432, -60, BAND_2_4_GHZ);
    analyze_ca(&s, &r);
    CHECK_EQ_INT(metric(&r, 1)->score_tenths, 1000);
}

static const char *cycle_text(const scan_buffer_t *s, const analysis_result_t *r)
{
    static char text[64 * 1024];
    FILE       *sink = tmpfile();
    size_t      n = 0;

    if (!sink) {
        CHECK(sink != NULL);
        text[0] = '\0';
        return text;
    }
    log_capture_begin();
    CHECK_EQ_INT(logger_events_enable(sink, NULL), 0);
    events_cycle(s, 0, r);
    (void)log_capture_end();
    rewind(sink);
    n = fread(text, 1, sizeof(text) - 1, sink);
    text[n] = '\0';
    fclose(sink);
    return text;
}

/** The line of @p text that starts with @p prefix, without its newline, or "". */
static const char *line_of(const char *text, const char *prefix)
{
    static char line[512];
    const char *p = strstr(text, prefix);
    const char *eol = p ? strchr(p, '\n') : NULL;
    size_t      len = p ? (eol ? (size_t)(eol - p) : strlen(p)) : 0;

    if (len >= sizeof(line)) {
        len = sizeof(line) - 1;
    }
    memcpy(line, p ? p : "", len);
    line[len] = '\0';
    return line;
}

/** The "score" value on channel @p ch's line in @p text. A failed check and "" if missing. */
static const char *printed_score(const char *text, uint8_t ch)
{
    static char score[16];
    char        key[64];
    const char *p;

    snprintf(key, sizeof(key), "\"type\":\"channel\",\"cycle\":0,\"ch\":%u,", (unsigned)ch);
    p = strstr(line_of(text, key), "\"score\":");
    CHECK(p != NULL);
    score[0] = '\0';
    if (p) {
        sscanf(p + strlen("\"score\":"), "%15[^,}]", score);
    }
    return score;
}

static const char *tenths_text(int32_t t)
{
    static char buf[16];
    long        a = t < 0 ? -(long)t : (long)t;

    snprintf(buf, sizeof(buf), "%s%ld.%ld", t < 0 ? "-" : "", a / 10, a % 10);
    return buf;
}

/*
 * 2.4 GHz: 237 over 2 * SCORE_SPAN on 1 (26.168) and 236 on 6 (26.25, half-way),
 * every other channel lower. On 5 GHz, DFS channel 52 outscores 36, the best channel without radar.
 */
static void build_rank_scan(scan_buffer_t *s)
{
    memset(s, 0, sizeof(*s));
    add_aps(s, 3, 1, 2412, -60, BAND_2_4_GHZ);
    add_ap(s, 1, 2412, -63, BAND_2_4_GHZ);
    add_ap(s, 2, 2417, -88, BAND_2_4_GHZ);
    add_aps(s, 3, 6, 2437, -60, BAND_2_4_GHZ);
    add_ap(s, 6, 2437, -62, BAND_2_4_GHZ);
    add_aps(s, 4, 11, 2462, -60, BAND_2_4_GHZ);

    add_aps(s, 3, 36, 5180, -60, BAND_5_GHZ);
    add_ap(s, 36, 5180, -63, BAND_5_GHZ);
    add_ap(s, 40, 5200, -54, BAND_5_GHZ);
    add_aps(s, 4, 40, 5200, -60, BAND_5_GHZ);
    add_aps(s, 4, 44, 5220, -60, BAND_5_GHZ);
    add_aps(s, 4, 48, 5240, -60, BAND_5_GHZ);
    add_aps(s, 3, 52, 5260, -60, BAND_5_GHZ);
    add_ap(s, 52, 5260, -89, BAND_5_GHZ);
    add_ap(s, 56, 5280, -54, BAND_5_GHZ);
    add_aps(s, 3, 56, 5280, -60, BAND_5_GHZ);
    add_aps(s, 4, 60, 5300, -60, BAND_5_GHZ);
    add_aps(s, 4, 64, 5320, -60, BAND_5_GHZ);
    for (int i = 0; i < 4; i++) {
        add_wide_ap(s, 100, 5500, -20, 160, 5570);
        add_wide_ap(s, 132, 5660, -20, 80, 5690);
        add_wide_ap(s, 149, 5745, -20, 160, 5815);
    }
}

/* Ranking by the exact load would pick 6 over 1. */
static void build_tenths_tie_scan(scan_buffer_t *s)
{
    memset(s, 0, sizeof(*s));
    add_aps(s, 5, 1, 2412, -60, BAND_2_4_GHZ);
    add_ap(s, 1, 2412, -65, BAND_2_4_GHZ);
    add_aps(s, 5, 6, 2437, -60, BAND_2_4_GHZ);
    add_ap(s, 6, 2437, -66, BAND_2_4_GHZ);
    add_aps(s, 6, 11, 2462, -60, BAND_2_4_GHZ);
}

static void test_scores_rank_as_printed(void)
{
    scan_buffer_t s;
    analysis_result_t r;

    build_rank_scan(&s);
    analyze_ca(&s, &r);

    CHECK_EQ_INT(load_n(metric(&r, 1)), 237);
    CHECK_EQ_INT(load_n(metric(&r, 6)), 236);
    CHECK_EQ_INT(load_n(metric(&r, 36)), 237);
    CHECK_EQ_INT(load_n(metric(&r, 52)), 185);
    CHECK_EQ_INT(metric(&r, 1)->score_tenths, 262);
    CHECK_EQ_INT(metric(&r, 6)->score_tenths, 263);
    CHECK_EQ_INT(metric(&r, 36)->score_tenths, 262);
    CHECK_EQ_INT(metric(&r, 52)->score_tenths, 312);
    CHECK_EQ_INT(r.best_channel_2_4ghz, 6);
    CHECK_EQ_INT(r.best_tenths_2_4ghz, 263);
    CHECK_EQ_INT(r.best_channel_5ghz, 149);
    CHECK_EQ_INT(r.best_tenths_5ghz, 259);
    CHECK_EQ_INT(r.best_tenths_5ghz, metric(&r, 149)->wide_tenths);
    CHECK_EQ_INT(metric(&r, 136)->cover_radios, 4);
    CHECK_EQ_INT(metric(&r, 104)->cover_radios, 4);

    const char *text = cycle_text(&s, &r);
    CHECK_STR(printed_score(text, 6), "26.3");
    CHECK_STR(printed_score(text, 1), "26.2");
    CHECK_STR(printed_score(text, 52), "31.2");
    for (size_t i = 0; i < r.channel_count; i++) {
        CHECK_STR(printed_score(text, r.channels[i].channel_number),
                  tenths_text(r.channels[i].score_tenths));
    }
    CHECK(strstr(text, "\"best_24_ch\":6,\"best_24_score\":26.3,"
                       "\"best_5_ch\":149,\"best_5_score\":25.9,") != NULL);

    build_tenths_tie_scan(&s);
    analyze_ca(&s, &r);
    CHECK_EQ_INT(load_n(metric(&r, 1)), 350);
    CHECK_EQ_INT(load_n(metric(&r, 6)), 348);
    CHECK_EQ_INT(load_n(metric(&r, 11)), 360);
    CHECK_EQ_INT(metric(&r, 11)->score_tenths, 189);
    text = cycle_text(&s, &r);
    CHECK_STR(printed_score(text, 1), "19.4");
    CHECK_STR(printed_score(text, 6), "19.4");
    CHECK_EQ_INT(r.best_channel_2_4ghz, 1);
    CHECK_EQ_INT(r.best_tenths_2_4ghz, 194);
}

static void test_half_way_tenths_round_up(void)
{
    scan_buffer_t s;
    analysis_result_t r;

    /* 11 scores exactly 8400 / 8000 = 1.05 (a float holds 1.0499999), 1 and 6 8400 / 8004. */
    memset(&s, 0, sizeof(s));
    for (int i = 0; i < 87; i++) {
        add_wide_ap(&s, 4, 2427, -40, 40, 2437);
    }
    add_wide_ap(&s, 4, 2427, -52, 40, 2437);
    add_ap(&s, 11, 2462, -89, BAND_2_4_GHZ);
    analyze_ca(&s, &r);

    CHECK_EQ_INT(load_n(metric(&r, 11)), 8000 - 84);
    CHECK_EQ_INT(load_n(metric(&r, 1)), 8004 - 84);
    CHECK_EQ_INT(metric(&r, 11)->score_tenths, 11);
    CHECK_EQ_INT(metric(&r, 1)->score_tenths, 10);
    CHECK_EQ_INT(metric(&r, 6)->score_tenths, 10);
    CHECK_EQ_INT(r.best_channel_2_4ghz, 11);
    CHECK_EQ_INT(r.best_tenths_2_4ghz, 11);
}

static void test_one_radio_two_entries(void)
{
    scan_buffer_t s;
    analysis_result_t r;

    memset(&s, 0, sizeof(s));
    add_ap(&s, 36, 5180, -60, BAND_5_GHZ);
    snprintf(s.entries[0].bssid, BSSID_STR_LEN, "02:00:00:00:02:a0");
    add_ap(&s, 36, 5180, -80, BAND_5_GHZ);
    snprintf(s.entries[1].bssid, BSSID_STR_LEN, "02:00:00:00:02:a1");
    analyze_ca(&s, &r);

    CHECK_EQ_INT(metric(&r, 36)->ap_count, 2);
    CHECK_EQ_INT(metric(&r, 36)->avg_signal_dbm, -70);
    CHECK_EQ_INT(metric(&r, 36)->max_signal_dbm, -60);
    CHECK_EQ_INT(metric(&r, 36)->same_radios, 1);
    CHECK_EQ_INT(metric(&r, 36)->same_n, 30);
}

static void test_forbidden_channel_ap_still_reaches(void)
{
    scan_buffer_t s;
    analysis_result_t r;

    memset(&s, 0, sizeof(s));
    add_ap(&s, scan_freq_to_channel(2472), 2472, -50, scan_freq_to_band(2472));
    add_ap(&s, scan_freq_to_channel(5600), 5600, -50, scan_freq_to_band(5600));
    analyze_ca(&s, &r);

    CHECK_EQ_INT(find_channel(&r, 13), -1);
    CHECK_EQ_INT(find_channel(&r, 120), -1);
    CHECK_EQ_INT(metric(&r, 11)->score_tenths, 483);
    CHECK_EQ_INT(metric(&r, 11)->overlap_radios, 1);
    CHECK_EQ_INT(metric(&r, 116)->score_tenths, 848);
    CHECK_EQ_INT(metric(&r, 116)->overlap_radios, 1);
}

static void test_busy_1_and_6_recommends_11(void)
{
    scan_buffer_t s;
    analysis_result_t r;
    memset(&s, 0, sizeof(s));
    for (int i = 0; i < 3; i++) {
        add_ap(&s, 1, 2412, -40, BAND_2_4_GHZ);
        add_ap(&s, 6, 2437, -40, BAND_2_4_GHZ);
    }
    channel_analyzer_analyze(regdomain_lookup("CA", NULL), &s, &r);
    CHECK_EQ_INT(r.best_channel_2_4ghz, 11);
}

static void test_regdomain_filters_channels(void)
{
    scan_buffer_t s;
    analysis_result_t ca, us;
    memset(&s, 0, sizeof(s));
    channel_analyzer_analyze(regdomain_lookup("CA", NULL), &s, &ca);
    channel_analyzer_analyze(regdomain_lookup("US", NULL), &s, &us);
    for (uint8_t ch = 120; ch <= 128; ch += 4) {
        CHECK_EQ_INT(find_channel(&ca, ch), -1);
    }
    CHECK(find_channel(&us, 120) >= 0);
    CHECK(us.channel_count > ca.channel_count);
}

static void test_analyze_ignores_unknown_channels(void)
{
    scan_buffer_t base, s;
    analysis_result_t want, got;
    memset(&base, 0, sizeof(base));
    add_ap(&base, 6, 2437, -50, BAND_2_4_GHZ);
    s = base;
    add_ap(&s, 0, 4940, -40, BAND_UNKNOWN);
    add_ap(&s, 0, 5955, -40, BAND_UNKNOWN);

    channel_analyzer_analyze(regdomain_lookup("CA", NULL), &base, &want);
    channel_analyzer_analyze(regdomain_lookup("CA", NULL), &s, &got);

    for (size_t i = 0; i < got.channel_count; i++) {
        CHECK(got.channels[i].channel_number != 0);
    }
    CHECK_EQ_INT(total_aps(&got), 1);
    CHECK_EQ_INT(got.channel_count, want.channel_count);
    for (size_t i = 0; i < got.channel_count && i < want.channel_count; i++) {
        CHECK_EQ_INT(got.channels[i].score_tenths, want.channels[i].score_tenths);
    }
    CHECK_EQ_INT(got.best_channel_2_4ghz, want.best_channel_2_4ghz);
}

static void test_analyze_off_grid_changes_nothing(void)
{
    scan_buffer_t base, s;
    analysis_result_t want, got;
    memset(&base, 0, sizeof(base));
    add_ap(&base, 1,  2412, -50, BAND_2_4_GHZ);
    add_ap(&base, 6,  2437, -50, BAND_2_4_GHZ);
    add_ap(&base, 11, 2462, -50, BAND_2_4_GHZ);
    s = base;
    /* Hand-set values would hide a wrong parser lookup. */
    add_ap(&s, scan_freq_to_channel(2413), 2413, -40, scan_freq_to_band(2413));
    add_ap(&s, scan_freq_to_channel(5190), 5190, -40, scan_freq_to_band(5190));

    channel_analyzer_analyze(regdomain_lookup("CA", NULL), &base, &want);
    channel_analyzer_analyze(regdomain_lookup("CA", NULL), &s, &got);

    CHECK_EQ_INT(got.channel_count, want.channel_count);
    for (size_t i = 0; i < got.channel_count && i < want.channel_count; i++) {
        CHECK_EQ_INT(got.channels[i].score_tenths, want.channels[i].score_tenths);
        CHECK_EQ_INT(got.channels[i].ap_count, want.channels[i].ap_count);
    }
    CHECK_EQ_INT(got.best_channel_2_4ghz, want.best_channel_2_4ghz);
    CHECK_EQ_INT(got.best_channel_5ghz, want.best_channel_5ghz);
    CHECK_EQ_INT(got.best_tenths_2_4ghz, want.best_tenths_2_4ghz);
    CHECK_EQ_INT(got.best_tenths_5ghz, want.best_tenths_5ghz);
}

static void test_analyze_channel_14_still_overlaps(void)
{
    scan_buffer_t empty, s;
    analysis_result_t want, got;
    memset(&empty, 0, sizeof(empty));
    memset(&s, 0, sizeof(s));
    add_ap(&s, 14, 2484, -50, BAND_2_4_GHZ);

    channel_analyzer_analyze(regdomain_lookup("CA", NULL), &empty, &want);
    channel_analyzer_analyze(regdomain_lookup("CA", NULL), &s, &got);

    /* 22 MHz from channel 11 counts as 20: the first channel outside. Channel 9 is 32 away. */
    CHECK_EQ_INT(metric(&got, 11)->score_tenths, 848);
    CHECK_EQ_INT(metric(&got, 11)->overlap_radios, 1);
    CHECK_EQ_INT(metric(&got, 9)->score_tenths, metric(&want, 9)->score_tenths);
    CHECK_EQ_INT(metric(&got, 9)->overlap_radios, 0);
}

/** ap_count of channel @p ch, or -1 (a failed check) if @p r lacks it. */
static long aps_on(const analysis_result_t *r, uint8_t ch)
{
    int idx = find_channel(r, ch);
    CHECK(idx >= 0);
    return idx >= 0 ? (long)r->channels[idx].ap_count : -1;
}

static void connect_to(scan_buffer_t *s, const char *bssid, uint16_t freq)
{
    memset(&s->link, 0, sizeof(s->link));
    s->link.connected = 1;
    s->link.freq_mhz  = freq;
    snprintf(s->link.bssid, sizeof(s->link.bssid), "%s", bssid);
}

static void check_same_metric(const channel_metric_t *got, const channel_metric_t *want)
{
    CHECK_EQ_INT(got->channel_number, want->channel_number);
    CHECK_EQ_INT(got->ap_count, want->ap_count);
    CHECK_EQ_INT(got->score_tenths, want->score_tenths);
    CHECK_EQ_INT(got->same_radios, want->same_radios);
    CHECK_EQ_INT(got->cover_radios, want->cover_radios);
    CHECK_EQ_INT(got->overlap_radios, want->overlap_radios);
    CHECK_EQ_INT(got->same_n, want->same_n);
    CHECK_EQ_INT(got->cover_n, want->cover_n);
    CHECK_EQ_INT(got->overlap_n, want->overlap_n);
}

static void check_same_result(const analysis_result_t *got, const analysis_result_t *want)
{
    CHECK_EQ_INT(got->channel_count, want->channel_count);
    for (size_t i = 0; i < got->channel_count && i < want->channel_count; i++) {
        check_same_metric(&got->channels[i], &want->channels[i]);
    }
    CHECK_EQ_INT(got->best_channel_2_4ghz, want->best_channel_2_4ghz);
    CHECK_EQ_INT(got->best_channel_5ghz, want->best_channel_5ghz);
    CHECK_EQ_INT(got->best_tenths_2_4ghz, want->best_tenths_2_4ghz);
    CHECK_EQ_INT(got->best_tenths_5ghz, want->best_tenths_5ghz);
}

static void test_unii4_ap_still_reaches(void)
{
    static const char *const countries[] = { "CA", "US" };

    for (size_t c = 0; c < 2; c++) {
        scan_buffer_t empty, s;
        analysis_result_t want, got;
        memset(&empty, 0, sizeof(empty));
        memset(&s, 0, sizeof(s));
        add_ap(&s, scan_freq_to_channel(5845), 5845, -50, scan_freq_to_band(5845));
        CHECK_EQ_INT(s.entries[0].channel, 169);

        channel_analyzer_analyze(regdomain_lookup(countries[c], NULL), &empty, &want);
        channel_analyzer_analyze(regdomain_lookup(countries[c], NULL), &s, &got);

        CHECK_EQ_INT(find_channel(&got, 169), -1);
        CHECK_EQ_INT(total_aps(&got), 0);
        CHECK_EQ_INT(metric(&got, 165)->score_tenths, 848);
        CHECK_EQ_INT(metric(&got, 165)->overlap_radios, 1);
        CHECK_EQ_INT(got.channel_count, want.channel_count);
        for (size_t i = 0; i < got.channel_count && i < want.channel_count; i++) {
            if (got.channels[i].channel_number != 165) {
                check_same_metric(&got.channels[i], &want.channels[i]);
            }
        }
        CHECK_EQ_INT(got.best_channel_5ghz, want.best_channel_5ghz);
    }
}

static void test_no_link_scores_everything(void)
{
    scan_buffer_t s;
    analysis_result_t r;
    long radios = 0;

    build_basic_scan(&s);
    snprintf(s.link.bssid, sizeof(s.link.bssid), "02:00:00:00:00:60");
    s.link.freq_mhz = 2462;                     /* not connected */
    analyze_ca(&s, &r);
    for (size_t i = 0; i < r.channel_count; i++) {
        radios += r.channels[i].same_radios;
    }
    CHECK_EQ_INT(radios, 8);
    CHECK_EQ_INT(metric(&r, 11)->same_n, 25);
    CHECK_EQ_INT(metric(&r, 11)->score_tenths, 627);
    CHECK_EQ_INT(r.best_channel_2_4ghz, 11);
}

static void test_same_router_out_of_every_group(void)
{
    scan_buffer_t with, without;
    analysis_result_t got, want;

    build_basic_scan(&without);
    connect_to(&without, "02:00:00:00:01:a0", 5180);
    with = without;
    add_wide_ap(&with, 36, 5180, -40, 80, 5210);       /* the connected AP */
    snprintf(with.entries[with.count - 1].bssid, BSSID_STR_LEN, "02:00:00:00:01:a0");
    add_wide_ap(&with, 36, 5180, -41, 80, 5210);       /* its guest network */
    snprintf(with.entries[with.count - 1].bssid, BSSID_STR_LEN, "02:00:00:00:01:a1");
    add_wide_ap(&with, 6, 2437, -45, 40, 2447);        /* its 2.4 GHz radio */
    snprintf(with.entries[with.count - 1].bssid, BSSID_STR_LEN, "02:00:00:00:01:a8");
    analyze_ca(&with, &got);
    analyze_ca(&without, &want);
    check_same_result(&got, &want);
    CHECK_EQ_INT(metric(&got, 44)->cover_radios, 0);
    CHECK_EQ_INT(metric(&got, 10)->cover_radios, 0);       /* the 40 MHz radio's secondary */
}

static void test_connected_ap_excluded(void)
{
    scan_buffer_t with, without;
    analysis_result_t got, want;

    build_basic_scan(&with);
    connect_to(&with, "02:00:00:00:00:60", 2462);   /* alone on ch 11 */
    memset(&without, 0, sizeof(without));
    for (size_t i = 0; i < with.count; i++) {
        if (i != 5) {                               /* everything but AP 06 */
            without.entries[without.count++] = with.entries[i];
        }
    }
    channel_analyzer_analyze(regdomain_lookup("CA", NULL), &with, &got);
    channel_analyzer_analyze(regdomain_lookup("CA", NULL), &without, &want);
    check_same_result(&got, &want);
    CHECK_EQ_INT(aps_on(&got, 11), 0);
}

static void test_analyze_off_table_link_keeps_neighbours(void)
{
    scan_buffer_t s;
    analysis_result_t r;

    memset(&s, 0, sizeof(s));
    /* The entry's BSSID is ...:00:10. The link (channel 181, not in the tables) is in its block. */
    add_ap(&s, scan_freq_to_channel(5180), 5180, -50, scan_freq_to_band(5180));
    connect_to(&s, "02:00:00:00:00:1f", 5905);
    channel_analyzer_analyze(regdomain_lookup("CA", NULL), &s, &r);
    CHECK_EQ_INT(aps_on(&r, 36), 1);
}

static void test_connected_ap_case_insensitive(void)
{
    scan_buffer_t s;
    analysis_result_t r;

    build_basic_scan(&s);
    snprintf(s.entries[5].bssid, sizeof(s.entries[5].bssid), "02:00:00:00:00:0a");
    connect_to(&s, "02:00:00:00:00:0A", 2462);
    channel_analyzer_analyze(regdomain_lookup("CA", NULL), &s, &r);
    CHECK_EQ_INT(aps_on(&r, 11), 0);
}

static void test_guest_network_excluded(void)
{
    scan_buffer_t s;
    analysis_result_t r;

    build_basic_scan(&s);
    add_ap(&s, 11, 2462, -66, BAND_2_4_GHZ);
    snprintf(s.entries[s.count - 1].bssid, BSSID_STR_LEN, "06:00:00:00:00:60");
    add_ap(&s, 11, 2462, -67, BAND_2_4_GHZ);
    snprintf(s.entries[s.count - 1].bssid, BSSID_STR_LEN, "02:00:00:00:00:61");
    connect_to(&s, "02:00:00:00:00:60", 2462);
    channel_analyzer_analyze(regdomain_lookup("CA", NULL), &s, &r);
    CHECK_EQ_INT(aps_on(&r, 11), 0);

    /* Out of the channels they reach too. */
    scan_buffer_t neighbours;
    analysis_result_t want;
    memset(&neighbours, 0, sizeof(neighbours));
    for (size_t i = 0; i < s.count; i++) {
        if (s.entries[i].freq_mhz != 2462) {
            neighbours.entries[neighbours.count++] = s.entries[i];
        }
    }
    channel_analyzer_analyze(regdomain_lookup("CA", NULL), &neighbours, &want);
    check_same_result(&r, &want);
}

static void test_lookalike_on_other_channel_counts(void)
{
    scan_buffer_t s;
    analysis_result_t r;

    memset(&s, 0, sizeof(s));
    add_ap(&s, 11, 2462, -65, BAND_2_4_GHZ);
    snprintf(s.entries[0].bssid, BSSID_STR_LEN, "02:00:00:00:00:06");
    add_ap(&s, 6, 2437, -60, BAND_2_4_GHZ);
    snprintf(s.entries[1].bssid, BSSID_STR_LEN, "02:00:00:00:00:07");
    connect_to(&s, "02:00:00:00:00:06", 2462);
    channel_analyzer_analyze(regdomain_lookup("CA", NULL), &s, &r);
    CHECK_EQ_INT(aps_on(&r, 6), 1);
    CHECK_EQ_INT(aps_on(&r, 11), 0);
}

static void test_same_oui_neighbour_counts(void)
{
    scan_buffer_t s;
    analysis_result_t r;

    build_basic_scan(&s);
    add_ap(&s, 11, 2462, -70, BAND_2_4_GHZ);
    snprintf(s.entries[s.count - 1].bssid, BSSID_STR_LEN, "02:00:00:11:22:60");
    connect_to(&s, "02:00:00:00:00:60", 2462);
    channel_analyzer_analyze(regdomain_lookup("CA", NULL), &s, &r);
    CHECK_EQ_INT(aps_on(&r, 11), 1);
}

static void test_next_address_block_counts(void)
{
    scan_buffer_t s;
    analysis_result_t r;

    memset(&s, 0, sizeof(s));
    add_ap(&s, 6, 2437, -50, BAND_2_4_GHZ);
    snprintf(s.entries[0].bssid, BSSID_STR_LEN, "02:11:22:33:44:50");
    add_ap(&s, 6, 2437, -60, BAND_2_4_GHZ);   /* same vendor, the next block */
    snprintf(s.entries[1].bssid, BSSID_STR_LEN, "02:11:22:33:44:60");
    connect_to(&s, "02:11:22:33:44:50", 2437);
    channel_analyzer_analyze(regdomain_lookup("CA", NULL), &s, &r);
    CHECK_EQ_INT(aps_on(&r, 6), 1);
}

static void test_router_other_band_excluded(void)
{
    scan_buffer_t s;
    analysis_result_t r;

    build_basic_scan(&s);
    add_ap(&s, 153, 5765, -62, BAND_5_GHZ);  /* the router's 5 GHz radio */
    snprintf(s.entries[s.count - 1].bssid, BSSID_STR_LEN, "02:00:00:00:00:6c");
    connect_to(&s, "02:00:00:00:00:60", 2462);
    channel_analyzer_analyze(regdomain_lookup("CA", NULL), &s, &r);
    CHECK_EQ_INT(aps_on(&r, 153), 0);

    add_ap(&s, 153, 5765, -70, BAND_5_GHZ);  /* the next block: a neighbour */
    snprintf(s.entries[s.count - 1].bssid, BSSID_STR_LEN, "02:00:00:00:00:71");
    channel_analyzer_analyze(regdomain_lookup("CA", NULL), &s, &r);
    CHECK_EQ_INT(aps_on(&r, 153), 1);
}

static void test_router_other_band_out_of_scores(void)
{
    scan_buffer_t with, without;
    analysis_result_t got, want;

    build_basic_scan(&without);
    connect_to(&without, "02:00:00:00:00:70", 5180);   /* AP 07, on ch 36 */
    with = without;
    add_ap(&with, 6, 2437, -45, BAND_2_4_GHZ);
    snprintf(with.entries[with.count - 1].bssid, BSSID_STR_LEN, "02:00:00:00:00:7c");
    channel_analyzer_analyze(regdomain_lookup("CA", NULL), &with, &got);
    channel_analyzer_analyze(regdomain_lookup("CA", NULL), &without, &want);
    check_same_result(&got, &want);
}

static void test_disconnected_link_excludes_nothing(void)
{
    scan_buffer_t plain, s;
    analysis_result_t got, want;

    build_basic_scan(&plain);
    build_basic_scan(&s);
    connect_to(&s, "02:00:00:00:00:60", 2462);
    s.link.connected = 0;
    channel_analyzer_analyze(regdomain_lookup("CA", NULL), &plain, &want);
    channel_analyzer_analyze(regdomain_lookup("CA", NULL), &s, &got);
    check_same_result(&got, &want);
    CHECK_EQ_INT(aps_on(&got, 11), 1);
}

/* --- the analyzer thread's events ------------------------------------------ */

typedef struct {
    scan_buffer_t       buf;
    pthread_mutex_t     mutex;
    pthread_cond_t      cond;
    channel_analyzer_t *analyzer;
    pthread_t           thread;
    char                path[64];
    FILE               *sink;
} arig_t;

static arig_t arig;

/** Mimic a scanner publish. @p failure NULL: a scan with results. */
static void arig_publish(uint64_t ts, uint64_t cycle, uint64_t overruns,
                         const char *failure)
{
    pthread_mutex_lock(&arig.mutex);
    arig.buf.timestamp_ns = ts;
    arig.buf.cycle        = cycle;
    arig.buf.overruns     = overruns;
    arig.buf.failure      = failure;
    pthread_cond_signal(&arig.cond);
    pthread_mutex_unlock(&arig.mutex);
}

/** The sink's text once it holds @p n lines of @p type, or NULL after 2 s. */
static const char *arig_wait_type(const char *type, int n)
{
    char key[48];

    snprintf(key, sizeof(key), "\"type\":\"%s\"", type);
    static char text[256 * 1024];

    for (int i = 0; i < 400; i++) {
        FILE  *f = fopen(arig.path, "rb");
        size_t len = f ? fread(text, 1, sizeof(text) - 1, f) : 0;
        int    seen = 0;

        if (f) {
            fclose(f);
        }
        text[len] = '\0';
        for (const char *p = text; (p = strstr(p, key)) != NULL; p++) {
            seen++;
        }
        if (seen >= n) {
            return text;
        }
        struct timespec ms5 = { 0, 5 * 1000 * 1000 };
        nanosleep(&ms5, NULL);
    }
    return NULL;
}

/** Number of overrun lines in @p text and the sum of their skipped counts. */
static long overrun_skips(const char *text, long *lines)
{
    static const char key[] = "\"type\":\"overrun\",\"skipped\":";
    long sum = 0;

    *lines = 0;
    for (const char *p = text; (p = strstr(p, key)) != NULL; p++) {
        sum += atol(p + sizeof(key) - 1);
        (*lines)++;
    }
    return sum;
}

/** Start an analyzer thread whose events go to a temporary file. */
static int arig_start(void)
{
    int fd;

    memset(&arig, 0, sizeof(arig));
    snprintf(arig.path, sizeof(arig.path), "/tmp/wsa-events-XXXXXX");
    fd = mkstemp(arig.path);
    if (fd < 0) {
        CHECK(fd >= 0);
        return -1;
    }
    arig.sink = fdopen(fd, "w");
    if (!arig.sink) {
        CHECK(arig.sink != NULL);
        close(fd);
        unlink(arig.path);
        return -1;
    }
    pthread_mutex_init(&arig.mutex, NULL);
    pthread_cond_init(&arig.cond, NULL);
    log_capture_begin();
    CHECK_EQ_INT(logger_events_enable(arig.sink, NULL), 0);
    arig.analyzer = channel_analyzer_init(regdomain_lookup("CA", NULL), &arig.buf,
                                          &arig.mutex, &arig.cond);
    if (!arig.analyzer ||
        pthread_create(&arig.thread, NULL, channel_analyzer_run, arig.analyzer) != 0) {
        CHECK(0);
        channel_analyzer_shutdown(arig.analyzer);
        (void)log_capture_end();
        fclose(arig.sink);
        unlink(arig.path);
        return -1;
    }

    return 0;
}

static const char *arig_stop(void)
{
    const char *log;

    pthread_cancel(arig.thread);              /* while it waits for the next publish */
    pthread_join(arig.thread, NULL);
    channel_analyzer_shutdown(arig.analyzer);
    log = log_capture_end();
    fclose(arig.sink);
    unlink(arig.path);
    pthread_cond_destroy(&arig.cond);
    CHECK_EQ_INT(pthread_mutex_trylock(&arig.mutex), 0);   /* released on cancel */
    pthread_mutex_unlock(&arig.mutex);
    pthread_mutex_destroy(&arig.mutex);
    return log;
}

static void test_missed_publish_keeps_its_overruns(void)
{
    long        lines;
    const char *out;

    if (arig_start() != 0) {
        return;
    }
    arig_publish(1000000, 0, 0, NULL);
    out = arig_wait_type("analysis", 1);
    CHECK(out != NULL);

    /* Two publishes before the analyzer wakes: slot 2 (one skip) is
       overwritten by slot 4 (another), so the analyzer never sees it. */
    pthread_mutex_lock(&arig.mutex);
    arig.buf.timestamp_ns = 2000000;
    arig.buf.cycle = 2, arig.buf.overruns = 1;
    arig.buf.timestamp_ns = 3000000;
    arig.buf.cycle = 4, arig.buf.overruns = 2;
    pthread_cond_signal(&arig.cond);
    pthread_mutex_unlock(&arig.mutex);
    out = arig_wait_type("analysis", 2);
    CHECK(out != NULL);
    if (out) {
        CHECK(strstr(out, "{\"schema\":2,\"type\":\"overrun\",\"skipped\":2,\"total\":2}\n"
                          "{\"schema\":2,\"type\":\"scan\",\"cycle\":4,") != NULL);
        CHECK(strstr(out, "\"cycle\":2,") == NULL);
    }

    /* A later increase reports the difference, not the total. */
    arig_publish(4000000, 7, 4, NULL);
    out = arig_wait_type("analysis", 3);
    CHECK(out != NULL);
    if (out) {
        CHECK_EQ_INT(overrun_skips(out, &lines), 4);
        CHECK_EQ_INT(lines, 2);
        CHECK(strstr(out, "{\"schema\":2,\"type\":\"overrun\",\"skipped\":2,\"total\":4}\n"
                          "{\"schema\":2,\"type\":\"scan\",\"cycle\":7,") != NULL);
    }

    (void)arig_stop();
}


static void test_failed_cycle_emits_scan_failed(void)
{
    const char       *out;
    const char       *log;
    analysis_result_t before, after;
    long              lines;

    if (arig_start() != 0) {
        return;
    }
    add_ap(&arig.buf, 6, 2437, -40, BAND_2_4_GHZ);   /* so the analysis isn't empty */
    arig_publish(1000000, 0, 0, NULL);
    CHECK(arig_wait_type("analysis", 1) != NULL);
    CHECK_EQ_INT(channel_analyzer_get_results(arig.analyzer, &before), 0);

    /* Slot 4 fails, after a publish the analyzer missed: three skips in all. */
    arig_publish(2000000, 4, 3, "SCAN_RESULTS failed");
    out = arig_wait_type("scan_failed", 1);
    CHECK(out != NULL);
    if (out) {
        CHECK(strstr(out, "{\"schema\":2,\"type\":\"overrun\",\"skipped\":3,\"total\":3}\n"
                          "{\"schema\":2,\"type\":\"scan_failed\",\"cycle\":4,"
                          "\"reason\":\"SCAN_RESULTS failed\"}\n") != NULL);
        CHECK(strstr(out, "\"type\":\"scan\",\"cycle\":4") == NULL);
    }
    CHECK_EQ_INT(channel_analyzer_get_results(arig.analyzer, &after), 0);
    CHECK_EQ_INT(after.best_channel_2_4ghz, before.best_channel_2_4ghz);
    CHECK_EQ_INT(after.best_tenths_2_4ghz, before.best_tenths_2_4ghz);

    arig_publish(3000000, 5, 3, NULL);
    out = arig_wait_type("analysis", 2);
    CHECK(out != NULL);
    if (out) {
        CHECK_EQ_INT(overrun_skips(out, &lines), 3);   /* not reported twice */
        CHECK_EQ_INT(lines, 1);
        CHECK(strstr(out, "\"type\":\"scan\",\"cycle\":5,") != NULL);
    }
    log = arig_stop();
    long analyses = 0;
    for (const char *q = log; (q = strstr(q, "Analysis complete")) != NULL; q++) {
        analyses++;
    }
    CHECK_EQ_INT(analyses, 2);                 /* the failed cycle isn't analyzed */
}

static const char *log_of_cycle(void (*build)(scan_buffer_t *))
{
    if (arig_start() != 0) {
        return "";
    }
    pthread_mutex_lock(&arig.mutex);            /* the thread reads timestamp_ns */
    build(&arig.buf);
    pthread_mutex_unlock(&arig.mutex);
    arig_publish(1000000, 0, 0, NULL);
    CHECK(arig_wait_type("analysis", 1) != NULL);
    return arig_stop();
}

static void test_logs_print_tenths(void)
{
    const char *log = log_of_cycle(build_rank_scan);

    CHECK(strstr(log, "Best 2.4GHz=ch6 (score=26.3)") != NULL);
    CHECK(strstr(log, "Best 5GHz=ch149 at 80 MHz assumed (score=25.9), radar ch100 (score=25.9)") != NULL);
    CHECK(strstr(line_of(log, "Ch   6 (2437 MHz) [2.4G]: "),
                 "same=3.9333 cover=0.0000 overlap=0.0000, score=26.3") != NULL);
    CHECK(strstr(line_of(log, "Ch   1 (2412 MHz) [2.4G]: "),
                 "same=3.9000 cover=0.0000 overlap=0.0333, score=26.2") != NULL);
    CHECK(strstr(line_of(log, "Ch 104 (5520 MHz) [5G]: "),
                 "same=0.0000 cover=4.0000 overlap=0.0000, score=25.9") != NULL);
    CHECK(strstr(line_of(log, "Ch   6 (2437 MHz) [2.4G]: "), "score=26.3, wide=26.3") != NULL);
    CHECK(strstr(line_of(log, "Ch 165 (5825 MHz) [5G]: "), ", wide=-") != NULL);
}

static void build_router_unseen(scan_buffer_t *s)
{
    build_router_at_40(s, 0);
}

static void build_router_at_40mhz(scan_buffer_t *s)
{
    build_router_at_40(s, 1);
}

static void test_log_shows_the_used_width_and_wide(void)
{
    const char *log = log_of_cycle(build_router_at_40mhz);

    CHECK(strstr(log, "Best 5GHz=ch44 at 40 MHz (score=100.0), radar ch52 (score=100.0)") != NULL);
    CHECK(strstr(line_of(log, "Ch  36 (5180 MHz) [5G]: "), "score=100.0, wide=58.3") != NULL);
}

static void test_log_names_the_width_and_radar(void)
{
    CHECK(strstr(log_of_cycle(build_radar_beside),
                 "Best 5GHz=ch40 at 80 MHz (score=67.7), radar ch100 (score=100.0)") != NULL);
    CHECK(strstr(log_of_cycle(build_router_unseen), "at 80 MHz assumed (score=") != NULL);

    const char *log = log_of_cycle(build_router_on_radar);

    CHECK(strstr(log, "Best 5GHz=ch52 at 80 MHz (score=100.0)") != NULL);
    CHECK(strstr(log, ", radar") == NULL);
}

static void test_floor_level_counts_no_radio(void)
{
    scan_buffer_t     s;
    analysis_result_t r;

    memset(&s, 0, sizeof(s));
    add_ap(&s, 6, 2437, -90, BAND_2_4_GHZ);
    channel_analyzer_analyze(regdomain_lookup("CA", NULL), &s, &r);
    CHECK_EQ_INT(metric(&r, 6)->ap_count, 1);
    CHECK_EQ_INT(metric(&r, 6)->same_radios, 0);
    CHECK_EQ_INT(metric(&r, 6)->same_n, 0);

    s.entries[0].signal_dbm = -89;
    channel_analyzer_analyze(regdomain_lookup("CA", NULL), &s, &r);
    CHECK_EQ_INT(metric(&r, 6)->same_radios, 1);
    CHECK_EQ_INT(metric(&r, 6)->same_n, 1);
}

static void test_golden_basic_scan(void)
{
    static const struct { uint8_t ch; int32_t tenths; } want[] = {
        { 1, 457 }, { 3, 214 }, { 6, 375 },
        { 11, 627 }, { 36, 583 }, { 149, 700 },
    };
    scan_buffer_t s;
    analysis_result_t r;
    build_basic_scan(&s);
    channel_analyzer_analyze(regdomain_lookup("CA", NULL), &s, &r);

    CHECK_EQ_INT(r.best_channel_2_4ghz, 11);
    CHECK_EQ_INT(r.best_channel_5ghz, 153);
    CHECK_EQ_INT(r.best_tenths_2_4ghz, 627);
    CHECK_EQ_INT(r.best_tenths_5ghz, 700);
    for (size_t i = 0; i < sizeof(want) / sizeof(want[0]); i++) {
        CHECK_EQ_INT(metric(&r, want[i].ch)->score_tenths, want[i].tenths);
    }
    CHECK_EQ_INT(total_aps(&r), 8);
}

int main(void)
{
    RUN(test_empty_scan_picks);
    RUN(test_best_20mhz_cannot_host);
    RUN(test_neighbours_secondary_passed_over);
    RUN(test_one_wide_neighbour_picks_44);
    RUN(test_radar_pick_beside_the_pick);
    RUN(test_router_on_radar_may_stay);
    RUN(test_router_at_40mhz);
    RUN(test_router_at_20mhz);
    RUN(test_router_at_160mhz);
    RUN(test_router_at_160mhz_lowest_is_the_last);
    RUN(test_router_seen_then_unseen);
    RUN(test_weak_neighbour_marks_its_secondary);
    RUN(test_only_a_wide_neighbour_marks_a_secondary);
    RUN(test_scores_ignore_pick_rules);
    RUN(test_five_radios_on_36);
    RUN(test_adjacent_5ghz_tail);
    RUN(test_wide_neighbour_covers);
    RUN(test_tie_across_groups);
    RUN(test_off_grid_best_score_is_not_picked);
    RUN(test_radar_best_score_is_not_picked);
    RUN(test_order_independent);
    RUN(test_strong_tails_cost_a_clear_channel);
    RUN(test_scores_rank_as_printed);
    RUN(test_half_way_tenths_round_up);
    RUN(test_one_radio_two_entries);
    RUN(test_forbidden_channel_ap_still_reaches);
    RUN(test_no_link_scores_everything);
    RUN(test_same_router_out_of_every_group);
    RUN(test_busy_1_and_6_recommends_11);
    RUN(test_regdomain_filters_channels);
    RUN(test_analyze_ignores_unknown_channels);
    RUN(test_analyze_off_grid_changes_nothing);
    RUN(test_unii4_ap_still_reaches);
    RUN(test_analyze_channel_14_still_overlaps);
    RUN(test_floor_level_counts_no_radio);
    RUN(test_golden_basic_scan);
    RUN(test_connected_ap_excluded);
    RUN(test_analyze_off_table_link_keeps_neighbours);
    RUN(test_connected_ap_case_insensitive);
    RUN(test_guest_network_excluded);
    RUN(test_lookalike_on_other_channel_counts);
    RUN(test_same_oui_neighbour_counts);
    RUN(test_next_address_block_counts);
    RUN(test_router_other_band_excluded);
    RUN(test_router_other_band_out_of_scores);
    RUN(test_disconnected_link_excludes_nothing);
    RUN(test_missed_publish_keeps_its_overruns);
    RUN(test_failed_cycle_emits_scan_failed);
    RUN(test_logs_print_tenths);
    RUN(test_log_names_the_width_and_radar);
    RUN(test_log_shows_the_used_width_and_wide);
    return test_finish();
}
