/**
 * @file test_events.c
 * @brief JSON event formatting (events.c) against golden files.
 *
 * WSA_UPDATE_GOLDEN=1 rewrites the goldens under tests/fixtures/ from the current output
 * instead of comparing. Review the diff before committing it.
 */

#include "channel_analyzer.h"
#include "events.h"
#include "log_capture.h"
#include "regdomain.h"
#include "scan_parse.h"
#include "test.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char text_[128 * 1024];

/** The whole of file @p path (or @p f when path is NULL) as a string. */
static const char *slurp(const char *path, FILE *f)
{
    size_t n = 0;
    FILE  *in = path ? fopen(path, "rb") : f;

    if (in) {
        if (!path) {
            fflush(in);
            rewind(in);
        }
        n = fread(text_, 1, sizeof(text_) - 1, in);
        CHECK(n < sizeof(text_) - 1);
        if (path) {
            fclose(in);
        }
    }
    text_[n] = '\0';
    return text_;
}

/* buf must hold 4096 bytes, like the scanner's reply buffer. */
static void load_scan_fixture(char *buf, const char *name)
{
    char  path[512];
    FILE *f;

    snprintf(path, sizeof(path), "%s/scan/%s", FIXTURE_DIR, name);
    f = fopen(path, "rb");
    CHECK(f != NULL);
    if (f) {
        fclose(f);
    }
    snprintf(buf, 4096, "%s", slurp(path, NULL));
}

static void check_golden_in(const char *out, const char *dir, const char *name)
{
    char        path[512];
    const char *update = getenv("WSA_UPDATE_GOLDEN");

    snprintf(path, sizeof(path), "%s/%s/%s", FIXTURE_DIR, dir, name);
    if (update && strcmp(update, "1") == 0) {
        FILE *f = fopen(path, "wb");
        int   ok = f != NULL && fputs(out, f) >= 0;

        if (f) {
            ok = (fclose(f) == 0) && ok;
        }
        CHECK(ok);
        printf("   (%s %s)\n", ok ? "rewrote" : "FAILED to rewrite", path);
        return;
    }
    FILE *f = fopen(path, "rb");
    CHECK(f != NULL);                        /* missing: run with WSA_UPDATE_GOLDEN=1 */
    if (f) {
        fclose(f);
    }
    CHECK_STR(out, slurp(path, NULL));
}

static void check_golden(const char *out, const char *name)
{
    check_golden_in(out, "jsonl", name);
}

/** The text events_cycle() writes to a fresh sink. */
static const char *run_cycle(const scan_buffer_t *scan, uint32_t skipped,
                             const analysis_result_t *result)
{
    static char out[sizeof(text_)];
    FILE       *sink = tmpfile();

    out[0] = '\0';
    CHECK(sink != NULL);
    if (!sink) {
        return out;
    }
    log_capture_begin();
    CHECK_EQ_INT(logger_events_enable(sink, NULL), 0);
    events_cycle(scan, skipped, result);
    (void)log_capture_end();
    snprintf(out, sizeof(out), "%s", slurp(NULL, sink));
    fclose(sink);
    CHECK(out[0] != '\0');
    return out;
}

static const char *cycle_output(const char *scan_name, int with_link)
{
    static scan_buffer_t     scan;
    static analysis_result_t result;
    char  buf[4096];

    memset(&scan, 0, sizeof(scan));
    load_scan_fixture(buf, scan_name);
    scan.count        = scan_parse_results(buf, scan.entries, MAX_SCAN_RESULTS);
    scan.cycle        = 3;
    scan.timestamp_ns = 12345000000ULL;
    scan.scan_ms      = 5053;
    scan.truncated    = 0;
    if (with_link) {
        load_scan_fixture(buf, "status-completed.txt");
        scan_parse_status(buf, &scan.link);
        load_scan_fixture(buf, "signal-poll.txt");
        scan_parse_signal_poll(buf, &scan.link);
    }
    channel_analyzer_analyze(regdomain_lookup("CA", NULL), &scan, &result);
    return run_cycle(&scan, 0, &result);
}

static void add_ap(scan_buffer_t *s, const char *bssid, uint16_t freq, int8_t dbm)
{
    scan_result_t *e = &s->entries[s->count++];

    memset(e, 0, sizeof(*e));
    snprintf(e->bssid, sizeof(e->bssid), "%s", bssid);
    snprintf(e->ssid, sizeof(e->ssid), "net-%02u", (unsigned)s->count);
    e->freq_mhz   = freq;
    e->channel    = scan_freq_to_channel(freq);
    e->band       = scan_freq_to_band(freq);
    e->signal_dbm = dbm;
}

static void test_json_escape_specials(void)
{
    char dst[64];

    events_json_escape(dst, sizeof(dst), "a\"b\\c");
    CHECK_STR(dst, "a\\\"b\\\\c");
    events_json_escape(dst, sizeof(dst), "\n");
    CHECK_STR(dst, "\\u000a");
    events_json_escape(dst, sizeof(dst), "\x7f");
    CHECK_STR(dst, "\\u007f");
    events_json_escape(dst, sizeof(dst), "\xc3");
    CHECK_STR(dst, "\\u00c3");
}

static void test_json_escape_no_split(void)
{
    char dst[8];

    CHECK_EQ_INT(events_json_escape(dst, 7, "abcde\""), 5);       /* \" needs 2 of 1 left */
    CHECK_STR(dst, "abcde");
    CHECK_EQ_INT(events_json_escape(dst, 8, "abcde\""), 7);       /* fits exactly */
    CHECK_STR(dst, "abcde\\\"");
    CHECK_EQ_INT(events_json_escape(dst, sizeof(dst), "ab\x01"), 2);   /* \u0001 needs 6 */
    CHECK_STR(dst, "ab");
}

static void test_start_line(void)
{
    FILE *sink = tmpfile();

    if (!sink) {
        CHECK(sink != NULL);
        return;
    }
    log_capture_begin();
    logger_events_enable(sink, NULL);
    events_start("bcm0", "CA", NULL, 10000, 0);
    events_start("bcm0", "US", "CA", 5000, 1000);
    (void)log_capture_end();

    CHECK_STR(slurp(NULL, sink),
              "{\"schema\":2,\"type\":\"start\",\"version\":\"" APP_VERSION "\","
              "\"iface\":\"bcm0\",\"country\":\"CA\",\"radio_country\":null,"
              "\"period_ms\":10000,\"wake_tolerance_ns\":0,\"score_model\":2,"
              "\"overlap_factor\":1.5,\"half_load\":1.4}\n"
              "{\"schema\":2,\"type\":\"start\",\"version\":\"" APP_VERSION "\","
              "\"iface\":\"bcm0\",\"country\":\"US\",\"radio_country\":\"CA\","
              "\"period_ms\":5000,\"wake_tolerance_ns\":1000,\"score_model\":2,"
              "\"overlap_factor\":1.5,\"half_load\":1.4}\n");
    fclose(sink);
}

static void test_shutdown_line(void)
{
    FILE *sink = tmpfile();

    if (!sink) {
        CHECK(sink != NULL);
        return;
    }
    log_capture_begin();
    logger_events_enable(sink, NULL);
    events_shutdown(1);
    (void)log_capture_end();

    CHECK_STR(slurp(NULL, sink), "{\"schema\":2,\"type\":\"shutdown\",\"exit_code\":1}\n");
    fclose(sink);
}

static void test_cycle_matches_golden(void)
{
    check_golden(cycle_output("basic.txt", 1), "basic-cycle.jsonl");
}

static void test_cycle_escaped_matches_golden(void)
{
    check_golden(cycle_output("escaped.txt", 0), "escaped-cycle.jsonl");
}

static void test_own_is_case_insensitive(void)
{
    static scan_buffer_t     scan;
    static analysis_result_t result;

    memset(&scan, 0, sizeof(scan));
    add_ap(&scan, "02:00:00:00:00:0a", 2462, -65);
    add_ap(&scan, "02:00:00:00:00:1b", 2412, -70);
    scan.link.connected = 1;
    snprintf(scan.link.bssid, sizeof(scan.link.bssid), "02:00:00:00:00:0A");
    channel_analyzer_analyze(regdomain_lookup("CA", NULL), &scan, &result);

    const char *out = run_cycle(&scan, 0, &result);
    CHECK(strstr(out, "\"bssid\":\"02:00:00:00:00:0a\",\"ssid\":\"net-01\",\"freq\":2462,"
                      "\"ch\":11,\"band\":\"2.4\",\"dbm\":-65,\"own\":true,"
                      "\"same_radio\":true,\"same_router\":true,") != NULL);
    CHECK(strstr(out, "\"excluded_aps\":1,") != NULL);
}

/*
 * What the fixtures can't reach: a link without signal or frequency, a band
 * without a recommendation, a cycle past 32 bits and a truncated reply.
 */
static void test_edge_cycle_matches_golden(void)
{
    static scan_buffer_t     scan;
    static analysis_result_t result;

    memset(&scan, 0, sizeof(scan));
    memset(&result, 0, sizeof(result));
    add_ap(&scan, "02:00:00:00:04:01", 2437, -48);
    scan.entries[0].ies = (ap_ies_t){ .width_mhz = 40, .center_mhz = 2447, .has_load = 1,
                                      .utilization_pct = 37, .stations = 2 };
    scan.cycle        = 1099511627776ULL;    /* 2^40 */
    scan.timestamp_ns = 9000000000000000000ULL;
    scan.scan_ms      = 30000;
    scan.truncated    = 1;
    scan.link.connected = 1;
    snprintf(scan.link.wpa_state, sizeof(scan.link.wpa_state), "COMPLETED");
    snprintf(scan.link.bssid, sizeof(scan.link.bssid), "02:00:00:00:03:02");
    snprintf(scan.link.ssid, sizeof(scan.link.ssid), "net-02");
    result.channel_count = 1;
    result.channels[0].channel_number = 6;
    result.channels[0].freq_mhz       = 2437;
    result.channels[0].band           = BAND_2_4_GHZ;
    result.channels[0].ap_count       = 1;
    result.channels[0].avg_signal_dbm = -48;
    result.channels[0].max_signal_dbm = -48;
    result.channels[0].same_radios    = 1;
    result.channels[0].same_n         = 30;
    result.channels[0].score_tenths   = 583;
    result.channels[0].wide_tenths    = 583;
    result.best_channel_2_4ghz = 6;
    result.best_tenths_2_4ghz  = 583;
    result.width_5ghz          = 80;
    result.width_5ghz_assumed  = 1;

    const char *out = run_cycle(&scan, 0, &result);
    CHECK(strstr(out, "\"freq\":null,\"rssi\":null,\"linkspeed\":null}") != NULL);
    CHECK(strstr(out, "\"best_5_ch\":null,\"best_5_score\":null") != NULL);
    CHECK(strstr(out, "\"best_5_radar_ch\":null,\"best_5_radar_score\":null}") != NULL);
    check_golden(out, "edge-cycle.jsonl");
}

/** The line in @p out holding @p key, without its newline, or "" when there is none. */
static const char *line_with(const char *out, const char *key)
{
    static char line[LOG_LINE_MAX];
    const char *p;
    size_t      n;

    line[0] = '\0';
    p = strstr(out, key);
    CHECK(p != NULL);
    if (p) {
        n = strcspn(p, "\n");
        snprintf(line, sizeof(line), "%.*s", (int)n, p);
    }
    return line;
}

static const char *channel_line(const char *out, unsigned cycle, unsigned ch)
{
    char key[64];

    snprintf(key, sizeof(key), "\"type\":\"channel\",\"cycle\":%u,\"ch\":%u,", cycle, ch);
    return line_with(out, key);
}

static const char *analysis_line(const char *out, unsigned cycle)
{
    char key[48];

    snprintf(key, sizeof(key), "\"type\":\"analysis\",\"cycle\":%u,", cycle);
    return line_with(out, key);
}

/** @p text with the start line's version replaced by 0.0.0, so a release needs no new golden. */
static const char *without_version(const char *text)
{
    static char out[sizeof(text_)];
    static const char key[] = "\"version\":\"" APP_VERSION "\"";
    const char *p = strstr(text, key);

    CHECK(p != NULL);
    if (!p) {
        return text;
    }
    snprintf(out, sizeof(out), "%.*s\"version\":\"0.0.0\"%s", (int)(p - text), text,
             p + strlen(key));
    return out;
}

static void test_model_cycle_matches_golden(void)
{
    static scan_buffer_t     scan;
    static analysis_result_t result;
    FILE *sink = tmpfile();

    if (!sink) {
        CHECK(sink != NULL);
        return;
    }
    memset(&scan, 0, sizeof(scan));
    add_ap(&scan, "02:00:00:00:01:10", 5180, -60);
    scan.entries[0].ies = (ap_ies_t){ .width_mhz = 80, .center_mhz = 5210 };
    add_ap(&scan, "02:00:00:00:02:10", 5220, -75);
    scan.entries[1].ies = (ap_ies_t){ .width_mhz = 20, .center_mhz = 5220 };
    add_ap(&scan, "02:00:00:00:03:10", 5240, -40);
    add_ap(&scan, "02:00:00:00:04:10", 2437, -70);
    add_ap(&scan, "02:00:00:00:05:10", 2432, -75);
    scan.cycle        = 7;
    scan.timestamp_ns = 70000000000ULL;
    scan.scan_ms      = 4000;
    channel_analyzer_analyze(regdomain_lookup("CA", NULL), &scan, &result);

    log_capture_begin();
    CHECK_EQ_INT(logger_events_enable(sink, NULL), 0);
    events_start("bcm0", "CA", "CA", 10000, 0);
    events_cycle(&scan, 0, &result);
    (void)log_capture_end();
    const char *out = slurp(NULL, sink);

    CHECK(strstr(channel_line(out, 7, 44),
                 "\"score\":40.6,\"pick_rule\":null,\"same_radios\":1,") != NULL);
    CHECK(strstr(channel_line(out, 7, 6), "\"score\":50.6,\"pick_rule\":null,") != NULL);
    CHECK(strstr(channel_line(out, 7, 6), "\"same_load\":0.6667,") != NULL);
    CHECK(strstr(channel_line(out, 7, 6), "\"overlap_load\":0.4667,\"wide_score\":50.6}") != NULL);
    CHECK(strstr(channel_line(out, 7, 44), "\"overlap_load\":0.5000,\"wide_score\":40.6}") != NULL);
    CHECK(strstr(channel_line(out, 7, 165), "\"wide_score\":null}") != NULL);
    CHECK(strstr(channel_line(out, 7, 5), "\"score\":49.1,\"pick_rule\":\"not_1_6_11\",") != NULL);
    CHECK(strstr(channel_line(out, 7, 52), "\"score\":65.1,\"pick_rule\":\"radar\",") != NULL);
    CHECK(strstr(channel_line(out, 7, 149), "\"score\":100.0,\"pick_rule\":null,") != NULL);
    CHECK(strstr(analysis_line(out, 7),
                 "\"width_5\":80,\"width_5_assumed\":true,\"radar_5\":false,"
                 "\"best_5_radar_ch\":100,\"best_5_radar_score\":100.0}") != NULL);
    CHECK(strstr(out, "\"penalty") == NULL);
    check_golden(without_version(out), "model-cycle.jsonl");
    fclose(sink);
}

static void add_wide_ap(scan_buffer_t *s, const char *bssid, uint16_t freq, int8_t dbm,
                        uint16_t width, uint16_t center)
{
    add_ap(s, bssid, freq, dbm);
    s->entries[s->count - 1].ies = (ap_ies_t){ .width_mhz = width, .center_mhz = center };
}

#define ROUTER  "02:00:00:00:0a:10"

/** Cycle @p n of pick-cycles.jsonl: a fresh scan, connected to ROUTER on @p link_freq unless 0. */
static scan_buffer_t *pick_scan(unsigned n, uint16_t link_freq)
{
    static scan_buffer_t scan;

    memset(&scan, 0, sizeof(scan));
    scan.cycle        = n;
    scan.timestamp_ns = n * 10000000000ULL;
    scan.scan_ms      = 4000;
    if (link_freq) {
        scan.link.connected = 1;
        scan.link.freq_mhz  = link_freq;
        snprintf(scan.link.wpa_state, sizeof(scan.link.wpa_state), "COMPLETED");
        snprintf(scan.link.bssid, sizeof(scan.link.bssid), ROUTER);
        snprintf(scan.link.ssid, sizeof(scan.link.ssid), "net-01");
    }
    return &scan;
}

static void emit_pick_cycle(const scan_buffer_t *scan)
{
    static analysis_result_t result;

    channel_analyzer_analyze(regdomain_lookup("CA", NULL), scan, &result);
    events_cycle(scan, 0, &result);
}

static void test_pick_cycles_match_golden(void)
{
    scan_buffer_t *s;
    FILE          *sink = tmpfile();

    if (!sink) {
        CHECK(sink != NULL);
        return;
    }
    log_capture_begin();
    CHECK_EQ_INT(logger_events_enable(sink, NULL), 0);
    events_start("bcm0", "CA", "CA", 10000, 0);

    s = pick_scan(1, 0);
    add_ap(s, "02:00:00:00:01:10", 5220, -65);
    add_ap(s, "02:00:00:00:02:10", 5785, -75);
    add_ap(s, "02:00:00:00:03:10", 2412, -85);
    add_ap(s, "02:00:00:00:04:10", 2437, -85);
    add_ap(s, "02:00:00:00:05:10", 2462, -85);
    emit_pick_cycle(s);

    s = pick_scan(2, 0);
    add_wide_ap(s, "02:00:00:00:01:10", 5180, -85, 80, 5210);
    add_wide_ap(s, "02:00:00:00:02:10", 5220, -70, 80, 5210);
    add_ap(s, "02:00:00:00:03:10", 5785, -50);
    emit_pick_cycle(s);

    s = pick_scan(3, 0);
    add_wide_ap(s, "02:00:00:00:01:10", 5180, -70, 80, 5210);
    add_ap(s, "02:00:00:00:02:10", 5785, -50);
    emit_pick_cycle(s);

    s = pick_scan(4, 5745);
    add_wide_ap(s, ROUTER, 5745, -45, 80, 5775);
    add_ap(s, "02:00:00:00:01:10", 5180, -70);
    add_ap(s, "02:00:00:00:02:10", 5260, -60);
    add_ap(s, "02:00:00:00:03:10", 5785, -65);
    emit_pick_cycle(s);

    s = pick_scan(5, 5260);
    add_wide_ap(s, ROUTER, 5260, -45, 80, 5290);
    add_ap(s, "02:00:00:00:01:10", 5180, -60);
    add_ap(s, "02:00:00:00:02:10", 5785, -60);
    emit_pick_cycle(s);

    s = pick_scan(6, 2437);
    add_ap(s, ROUTER, 2437, -40);
    add_wide_ap(s, "02:00:00:00:0a:11", 5180, -50, 40, 5190);
    add_ap(s, "02:00:00:00:01:10", 5200, -60);
    emit_pick_cycle(s);

    s = pick_scan(7, 5260);
    add_wide_ap(s, ROUTER, 5260, -45, 80, 5290);
    add_ap(s, "02:00:00:00:01:10", 5180, -60);
    emit_pick_cycle(s);

    (void)log_capture_end();
    const char *out = slurp(NULL, sink);

    CHECK(strstr(analysis_line(out, 1),
                 "\"best_24_ch\":1,\"best_24_score\":89.4,\"best_5_ch\":149,"
                 "\"best_5_score\":73.7,") != NULL);
    CHECK(strstr(analysis_line(out, 1),
                 "\"width_5\":80,\"width_5_assumed\":true,\"radar_5\":false,"
                 "\"best_5_radar_ch\":52,\"best_5_radar_score\":100.0}") != NULL);
    CHECK(strstr(channel_line(out, 1, 3), "\"score\":93.3,\"pick_rule\":\"not_1_6_11\",") != NULL);
    CHECK(strstr(channel_line(out, 1, 165), "\"score\":100.0,") != NULL);
    CHECK(strstr(channel_line(out, 1, 165), "\"wide_score\":null}") != NULL);

    CHECK(strstr(analysis_line(out, 2), "\"best_5_ch\":36,\"best_5_score\":67.7,") != NULL);
    CHECK(strstr(channel_line(out, 2, 40), "\"score\":75.0,") != NULL);
    CHECK(strstr(channel_line(out, 2, 40), "\"wide_score\":67.7}") != NULL);

    CHECK(strstr(analysis_line(out, 3), "\"best_5_ch\":44,\"best_5_score\":67.7,") != NULL);

    CHECK(strstr(analysis_line(out, 4), "\"best_5_ch\":40,\"best_5_score\":67.7,") != NULL);
    CHECK(strstr(analysis_line(out, 4), "\"excluded_aps\":1,") != NULL);
    CHECK(strstr(analysis_line(out, 4), "\"width_5_assumed\":false,") != NULL);
    CHECK(strstr(analysis_line(out, 4),
                 "\"best_5_radar_ch\":100,\"best_5_radar_score\":100.0}") != NULL);

    CHECK(strstr(analysis_line(out, 5), "\"best_5_ch\":52,\"best_5_score\":100.0,") != NULL);
    CHECK(strstr(analysis_line(out, 5),
                 "\"radar_5\":true,\"best_5_radar_ch\":52,\"best_5_radar_score\":100.0}")
          != NULL);

    CHECK(strstr(analysis_line(out, 6), "\"best_5_ch\":44,\"best_5_score\":100.0,") != NULL);
    CHECK(strstr(analysis_line(out, 6), "\"excluded_aps\":2,") != NULL);
    CHECK(strstr(analysis_line(out, 6), "\"width_5\":40,\"width_5_assumed\":false,") != NULL);
    CHECK(strstr(channel_line(out, 6, 36), "\"wide_score\":58.3}") != NULL);
    CHECK(strstr(channel_line(out, 6, 40), "\"wide_score\":58.3}") != NULL);
    CHECK(strstr(channel_line(out, 6, 116), "\"wide_score\":null}") != NULL);
    CHECK(strstr(channel_line(out, 6, 165), "\"wide_score\":null}") != NULL);

    /* 52-64 and 149-161 tie at 100.0 with radar allowed: the block without radar wins. */
    CHECK(strstr(analysis_line(out, 7), "\"best_5_ch\":149,\"best_5_score\":100.0,") != NULL);
    CHECK(strstr(analysis_line(out, 7),
                 "\"radar_5\":true,\"best_5_radar_ch\":52,\"best_5_radar_score\":100.0}")
          != NULL);
    check_golden(without_version(out), "pick-cycles.jsonl");
    fclose(sink);
}

/* Also a re-score fixture, so the tool must reproduce a radar score below 100.0. */
static void test_radar_pick_below_100(void)
{
    scan_buffer_t *s = pick_scan(1, 5180);
    FILE          *sink = tmpfile();

    if (!sink) {
        CHECK(sink != NULL);
        return;
    }
    add_wide_ap(s, ROUTER, 5180, -45, 160, 5250);
    add_ap(s, "02:00:00:00:01:10", 5220, -60);
    log_capture_begin();
    CHECK_EQ_INT(logger_events_enable(sink, NULL), 0);
    events_start("bcm0", "CA", "CA", 10000, 0);
    emit_pick_cycle(s);
    (void)log_capture_end();
    const char *out = slurp(NULL, sink);

    CHECK(strstr(analysis_line(out, 1), "\"best_5_ch\":36,\"best_5_score\":58.3,") != NULL);
    CHECK(strstr(analysis_line(out, 1),
                 "\"radar_5\":true,\"best_5_radar_ch\":36,\"best_5_radar_score\":58.3}")
          != NULL);
    check_golden_in(without_version(out), "rescore", "radar-pick.jsonl");
    fclose(sink);
}

/* Every field wider than the analyzer can produce: the line must still fit the logger's. */
static void test_longest_channel_line(void)
{
    static scan_buffer_t     scan;
    static analysis_result_t result;
    channel_metric_t        *m = &result.channels[0];
    static const char want[] =
        "{\"schema\":2,\"type\":\"channel\",\"cycle\":18446744073709551615,\"ch\":177,"
        "\"freq\":5885,\"band\":\"2.4\",\"aps\":9999,\"avg_dbm\":-128,\"max_dbm\":-128,"
        "\"score\":100.0,\"pick_rule\":\"not_1_6_11\","
        "\"same_radios\":9997,\"cover_radios\":9998,\"overlap_radios\":9999,"
        "\"same_load\":999.9000,\"cover_load\":999.9333,\"overlap_load\":999.9667,"
        "\"wide_score\":100.0}\n";

    memset(&scan, 0, sizeof(scan));
    memset(&result, 0, sizeof(result));
    scan.cycle           = 18446744073709551615ULL;
    result.channel_count = 1;
    m->channel_number    = 177;
    m->freq_mhz          = 5885;
    m->band              = BAND_2_4_GHZ;
    m->ap_count          = 9999;
    m->avg_signal_dbm    = -128;
    m->max_signal_dbm    = -128;
    m->score_tenths      = 1000;
    m->pick_rule         = PICK_RULE_NOT_1_6_11;
    m->same_radios       = 9997;
    m->cover_radios      = 9998;
    m->overlap_radios    = 9999;
    m->same_n            = 29997;
    m->cover_n           = 29998;
    m->overlap_n         = 29999;
    m->wide_tenths       = 1000;

    const char *out = run_cycle(&scan, 0, &result);
    CHECK(strlen(want) < LOG_LINE_MAX);
    CHECK(strstr(out, want) != NULL);
    CHECK(strstr(out, "\"type\":\"dropped\"") == NULL);
}

/* A BSSID that needs escaping is never the router's, so excluded_aps is 0 at the widest. */
static void test_longest_analysis_line(void)
{
    static scan_buffer_t     scan;
    static analysis_result_t result;
    static const char want[] =
        "{\"schema\":2,\"type\":\"analysis\",\"cycle\":18446744073709551615,"
        "\"best_24_ch\":255,\"best_24_score\":100.0,\"best_5_ch\":255,\"best_5_score\":100.0,"
        "\"excluded_bssid\":\"\\u0001\\u0001\\u0001\\u0001\\u0001\\u0001\\u0001\\u0001"
        "\\u0001\\u0001\\u0001\\u0001\\u0001\\u0001\\u0001\\u0001\\u0001\","
        "\"excluded_aps\":0,\"width_5\":160,\"width_5_assumed\":false,"
        "\"radar_5\":false,\"best_5_radar_ch\":255,\"best_5_radar_score\":100.0}\n";

    memset(&scan, 0, sizeof(scan));
    memset(&result, 0, sizeof(result));
    scan.cycle          = 18446744073709551615ULL;
    scan.link.connected = 1;
    memset(scan.link.bssid, 0x01, BSSID_STR_LEN - 1);
    result.best_channel_2_4ghz = 255;
    result.best_tenths_2_4ghz  = 1000;
    result.best_channel_5ghz   = 255;
    result.best_tenths_5ghz    = 1000;
    result.width_5ghz          = 160;
    result.radar_channel_5ghz  = 255;
    result.radar_tenths_5ghz   = 1000;

    const char *out = run_cycle(&scan, 0, &result);
    CHECK(strlen(want) < LOG_LINE_MAX);
    CHECK(strstr(out, want) != NULL);
    CHECK(strstr(out, "\"type\":\"dropped\"") == NULL);
}

static void test_scores_print_from_tenths(void)
{
    static const struct { int32_t tenths; const char *text; } cases[] = {
        { 0, "0.0" }, { 5, "0.5" }, { -5, "-0.5" }, { -10, "-1.0" }, { 263, "26.3" },
        { 1000, "100.0" },
    };
    static scan_buffer_t     scan;
    static analysis_result_t result;

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        char want[128];

        memset(&scan, 0, sizeof(scan));
        memset(&result, 0, sizeof(result));
        result.channel_count = 1;
        result.channels[0].channel_number = 36;
        result.channels[0].freq_mhz       = 5180;
        result.channels[0].band           = BAND_5_GHZ;
        result.channels[0].score_tenths   = cases[i].tenths;
        result.best_channel_5ghz = 36;
        result.best_tenths_5ghz  = cases[i].tenths;

        const char *out = run_cycle(&scan, 0, &result);
        snprintf(want, sizeof(want), "\"max_dbm\":null,\"score\":%s,\"pick_rule\":", cases[i].text);
        CHECK(strstr(out, want) != NULL);
        snprintf(want, sizeof(want), "\"best_5_ch\":36,\"best_5_score\":%s,", cases[i].text);
        CHECK(strstr(out, want) != NULL);
    }
}

static void test_ap_ies_null_when_unknown(void)
{
    static scan_buffer_t     scan;
    static analysis_result_t result;

    memset(&scan, 0, sizeof(scan));
    add_ap(&scan, "02:00:00:00:00:70", 2412, -50);
    add_ap(&scan, "02:00:00:00:00:71", 2437, -60);
    scan.entries[1].ies.has_load = 1;                /* an empty BSS, not an unknown one */
    channel_analyzer_analyze(regdomain_lookup("CA", NULL), &scan, &result);

    const char *out = run_cycle(&scan, 0, &result);
    CHECK(strstr(out, "\"same_router\":false,\"width\":null,\"center\":null,"
                      "\"stations\":null,\"utilization\":null}") != NULL);
    CHECK(strstr(out, "\"width\":null,\"center\":null,\"stations\":0,\"utilization\":0}")
          != NULL);
}

static void test_half_known_width_is_null(void)
{
    static scan_buffer_t     scan;
    static analysis_result_t result;

    memset(&scan, 0, sizeof(scan));
    add_ap(&scan, "02:00:00:00:00:72", 2412, -50);
    add_ap(&scan, "02:00:00:00:00:73", 2437, -60);
    scan.entries[0].ies.width_mhz  = 40;
    scan.entries[1].ies.center_mhz = 2447;
    channel_analyzer_analyze(regdomain_lookup("CA", NULL), &scan, &result);

    const char *out = run_cycle(&scan, 0, &result);
    CHECK(strstr(out, "\"width\":40") == NULL);
    CHECK(strstr(out, "\"center\":2447") == NULL);
    CHECK(strstr(out, "\"dbm\":-50,\"own\":false,\"same_radio\":false,\"same_router\":false,"
                      "\"width\":null,\"center\":null,") != NULL);
    CHECK(strstr(out, "\"dbm\":-60,\"own\":false,\"same_radio\":false,\"same_router\":false,"
                      "\"width\":null,\"center\":null,") != NULL);
}

static void test_width_without_load(void)
{
    static scan_buffer_t     scan;
    static analysis_result_t result;

    memset(&scan, 0, sizeof(scan));
    add_ap(&scan, "02:00:00:00:00:74", 2412, -50);
    add_ap(&scan, "02:00:00:00:00:75", 2437, -60);
    scan.entries[0].ies = (ap_ies_t){ .width_mhz = 40, .center_mhz = 2422 };
    scan.entries[1].ies = (ap_ies_t){ .has_load = 1, .utilization_pct = 9, .stations = 3 };
    channel_analyzer_analyze(regdomain_lookup("CA", NULL), &scan, &result);

    const char *out = run_cycle(&scan, 0, &result);
    CHECK(strstr(out, "\"width\":40,\"center\":2422,\"stations\":null,\"utilization\":null}")
          != NULL);
    CHECK(strstr(out, "\"width\":null,\"center\":null,\"stations\":3,\"utilization\":9}")
          != NULL);
}

static void test_guest_is_same_radio_not_own(void)
{
    static scan_buffer_t     scan;
    static analysis_result_t result;

    memset(&scan, 0, sizeof(scan));
    add_ap(&scan, "02:00:00:00:00:06", 2462, -65);
    add_ap(&scan, "06:00:00:00:00:06", 2462, -66);   /* its guest network */
    add_ap(&scan, "02:00:00:11:22:33", 2462, -70);   /* a neighbour */
    scan.link.connected = 1;
    scan.link.freq_mhz  = 2462;
    snprintf(scan.link.bssid, sizeof(scan.link.bssid), "02:00:00:00:00:06");
    channel_analyzer_analyze(regdomain_lookup("CA", NULL), &scan, &result);

    const char *out = run_cycle(&scan, 0, &result);
    CHECK(strstr(out, "\"bssid\":\"06:00:00:00:00:06\",\"ssid\":\"net-02\",\"freq\":2462,"
                      "\"ch\":11,\"band\":\"2.4\",\"dbm\":-66,\"own\":false,"
                      "\"same_radio\":true,\"same_router\":true,") != NULL);
    CHECK(strstr(out, "\"dbm\":-70,\"own\":false,\"same_radio\":false,"
                      "\"same_router\":false,") != NULL);
    CHECK(strstr(out, "\"excluded_aps\":2,") != NULL);
    CHECK(strstr(out, "\"ch\":11,\"freq\":2462,\"band\":\"2.4\",\"aps\":1,") != NULL);
}

static void test_router_other_band_is_same_router(void)
{
    static scan_buffer_t     scan;
    static analysis_result_t result;

    memset(&scan, 0, sizeof(scan));
    add_ap(&scan, "02:00:00:00:00:60", 2462, -42);
    add_ap(&scan, "02:00:00:00:00:6c", 5765, -62);   /* the router's 5 GHz radio */
    scan.link.connected = 1;
    scan.link.freq_mhz  = 2462;
    snprintf(scan.link.bssid, sizeof(scan.link.bssid), "02:00:00:00:00:60");
    channel_analyzer_analyze(regdomain_lookup("CA", NULL), &scan, &result);

    const char *out = run_cycle(&scan, 0, &result);
    CHECK(strstr(out, "\"dbm\":-42,\"own\":true,\"same_radio\":true,\"same_router\":true,") != NULL);
    CHECK(strstr(out, "\"dbm\":-62,\"own\":false,\"same_radio\":false,\"same_router\":true,") != NULL);
    CHECK(strstr(out, "\"excluded_aps\":2,") != NULL);
    CHECK(strstr(out, "\"ch\":153,\"freq\":5765,\"band\":\"5\",\"aps\":0,") != NULL);
}

static void test_cycle_starts_with_its_overrun(void)
{
    static scan_buffer_t     scan;
    static analysis_result_t result;

    memset(&scan, 0, sizeof(scan));
    memset(&result, 0, sizeof(result));
    scan.cycle    = 2;
    scan.overruns = 4;
    static const char head[] =
        "{\"schema\":2,\"type\":\"overrun\",\"skipped\":1,\"total\":4}\n"
        "{\"schema\":2,\"type\":\"scan\",\"cycle\":2,";
    const char *out = run_cycle(&scan, 1, &result);
    CHECK(strncmp(out, head, sizeof(head) - 1) == 0);
}

static void test_scan_failed_line(void)
{
    static scan_buffer_t scan;
    FILE *sink = tmpfile();

    if (!sink) {
        CHECK(sink != NULL);
        return;
    }
    memset(&scan, 0, sizeof(scan));
    scan.cycle    = 5;
    scan.overruns = 3;
    scan.failure  = "a \"quoted\" reason";
    log_capture_begin();
    logger_events_enable(sink, NULL);
    events_scan_failed(&scan, 2);
    (void)log_capture_end();

    CHECK_STR(slurp(NULL, sink),
              "{\"schema\":2,\"type\":\"overrun\",\"skipped\":2,\"total\":3}\n"
              "{\"schema\":2,\"type\":\"scan_failed\",\"cycle\":5,"
              "\"reason\":\"a \\\"quoted\\\" reason\"}\n");
    fclose(sink);
}

static void test_disabled_is_silent(void)
{
    static scan_buffer_t     scan;
    static analysis_result_t result;
    FILE *sink = tmpfile();

    if (!sink) {
        CHECK(sink != NULL);
        return;
    }
    memset(&scan, 0, sizeof(scan));
    channel_analyzer_analyze(regdomain_lookup("CA", NULL), &scan, &result);
    log_capture_begin();
    logger_events_enable(sink, NULL);
    logger_events_enable(NULL, NULL);
    events_start("bcm0", "CA", NULL, 10000, 0);
    events_cycle(&scan, 1, &result);
    events_scan_failed(&scan, 1);
    events_shutdown(0);
    (void)log_capture_end();

    CHECK_STR(slurp(NULL, sink), "");
    fclose(sink);
}

static void test_ap_unknown_frequency_label(void)
{
    static scan_buffer_t     scan;
    static analysis_result_t result;

    memset(&scan, 0, sizeof(scan));
    add_ap(&scan, "02:00:00:00:00:10", 2413, -60);
    add_ap(&scan, "02:00:00:00:01:10", 4940, -60);
    add_ap(&scan, "02:00:00:00:02:10", 5190, -60);
    add_ap(&scan, "02:00:00:00:03:10", 5955, -60);
    channel_analyzer_analyze(regdomain_lookup("CA", NULL), &scan, &result);

    const char *out = run_cycle(&scan, 0, &result);
    CHECK(strstr(out, "\"freq\":2413,\"ch\":0,\"band\":\"2.4\"") != NULL);
    CHECK(strstr(out, "\"freq\":4940,\"ch\":0,\"band\":\"2.4\"") != NULL);
    CHECK(strstr(out, "\"freq\":5190,\"ch\":0,\"band\":\"5\"") != NULL);
    CHECK(strstr(out, "\"freq\":5955,\"ch\":0,\"band\":\"5\"") != NULL);
}

int main(void)
{
    RUN(test_json_escape_specials);
    RUN(test_json_escape_no_split);
    RUN(test_start_line);
    RUN(test_shutdown_line);
    RUN(test_cycle_matches_golden);
    RUN(test_cycle_escaped_matches_golden);
    RUN(test_own_is_case_insensitive);
    RUN(test_edge_cycle_matches_golden);
    RUN(test_model_cycle_matches_golden);
    RUN(test_pick_cycles_match_golden);
    RUN(test_radar_pick_below_100);
    RUN(test_longest_channel_line);
    RUN(test_longest_analysis_line);
    RUN(test_scores_print_from_tenths);
    RUN(test_ap_ies_null_when_unknown);
    RUN(test_half_known_width_is_null);
    RUN(test_width_without_load);
    RUN(test_guest_is_same_radio_not_own);
    RUN(test_router_other_band_is_same_router);
    RUN(test_ap_unknown_frequency_label);
    RUN(test_cycle_starts_with_its_overrun);
    RUN(test_scan_failed_line);
    RUN(test_disabled_is_silent);
    return test_finish();
}
