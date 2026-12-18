/**
 * @file test_channel_analyzer.c
 * @brief Scoring and recommendation (channel_analyzer_analyze()).
 */

#include "channel_analyzer.h"
#include "log_capture.h"
#include "regdomain.h"
#include "scan_parse.h"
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

static void test_empty_scan_picks_first_bonus_channels(void)
{
    /* No APs: 1/6/11 get the non-overlap bonus and the earliest wins ties
       (strict >); 36 is the first non-DFS 5 GHz channel. */
    scan_buffer_t s;
    analysis_result_t r;
    memset(&s, 0, sizeof(s));
    channel_analyzer_analyze(regdomain_lookup("CA", NULL), &s, &r);
    CHECK_EQ_INT(r.best_channel_2_4ghz, 1);
    CHECK_EQ_INT(r.best_channel_5ghz, 36);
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
        CHECK_NEAR(got.channels[i].score, want.channels[i].score, 1e-6);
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
        CHECK(got.channels[i].score == want.channels[i].score);
        CHECK_EQ_INT(got.channels[i].ap_count, want.channels[i].ap_count);
    }
    CHECK_EQ_INT(got.best_channel_2_4ghz, want.best_channel_2_4ghz);
    CHECK_EQ_INT(got.best_channel_5ghz, want.best_channel_5ghz);
    CHECK(got.best_score_2_4ghz == want.best_score_2_4ghz);
    CHECK(got.best_score_5ghz == want.best_score_5ghz);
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

    /* Channel 11 is 3 apart: W_OVERLAP_PENALTY (10) times 2/5. Channel 9 is 5 apart. */
    int w11 = find_channel(&want, 11), g11 = find_channel(&got, 11);
    int w9  = find_channel(&want, 9),  g9  = find_channel(&got, 9);
    CHECK(w11 >= 0 && g11 >= 0 && w9 >= 0 && g9 >= 0);
    if (w11 >= 0 && g11 >= 0 && w9 >= 0 && g9 >= 0) {
        CHECK_NEAR(want.channels[w11].score - got.channels[g11].score, 4.0, 1e-4);
        CHECK(got.channels[g9].score == want.channels[w9].score);
    }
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

static void check_same_result(const analysis_result_t *got, const analysis_result_t *want)
{
    CHECK_EQ_INT(got->channel_count, want->channel_count);
    for (size_t i = 0; i < got->channel_count && i < want->channel_count; i++) {
        CHECK_EQ_INT(got->channels[i].ap_count, want->channels[i].ap_count);
        CHECK_NEAR(got->channels[i].score, want->channels[i].score, 1e-4);
    }
    CHECK_EQ_INT(got->best_channel_2_4ghz, want->best_channel_2_4ghz);
    CHECK_EQ_INT(got->best_channel_5ghz, want->best_channel_5ghz);
}

static void test_analyze_unii4_ap_is_no_candidate(void)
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
        check_same_result(&got, &want);
    }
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

    /* Out of the overlap penalty on channels 7-10 too. */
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

static void test_router_other_band_out_of_overlap_penalty(void)
{
    scan_buffer_t with, without;
    analysis_result_t got, want;

    /* The router's ch 6 radio adds no overlap penalty to ch 2-10. */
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
        CHECK(strstr(out, "{\"schema\":1,\"type\":\"overrun\",\"skipped\":2,\"total\":2}\n"
                          "{\"schema\":1,\"type\":\"scan\",\"cycle\":4,") != NULL);
        CHECK(strstr(out, "\"cycle\":2,") == NULL);
    }

    /* A later increase reports the difference, not the total. */
    arig_publish(4000000, 7, 4, NULL);
    out = arig_wait_type("analysis", 3);
    CHECK(out != NULL);
    if (out) {
        CHECK_EQ_INT(overrun_skips(out, &lines), 4);
        CHECK_EQ_INT(lines, 2);
        CHECK(strstr(out, "{\"schema\":1,\"type\":\"overrun\",\"skipped\":2,\"total\":4}\n"
                          "{\"schema\":1,\"type\":\"scan\",\"cycle\":7,") != NULL);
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
        CHECK(strstr(out, "{\"schema\":1,\"type\":\"overrun\",\"skipped\":3,\"total\":3}\n"
                          "{\"schema\":1,\"type\":\"scan_failed\",\"cycle\":4,"
                          "\"reason\":\"SCAN_RESULTS failed\"}\n") != NULL);
        CHECK(strstr(out, "\"type\":\"scan\",\"cycle\":4") == NULL);
    }
    CHECK_EQ_INT(channel_analyzer_get_results(arig.analyzer, &after), 0);
    CHECK_EQ_INT(after.best_channel_2_4ghz, before.best_channel_2_4ghz);
    CHECK_NEAR(after.best_score_2_4ghz, before.best_score_2_4ghz, 1e-6);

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

static void test_golden_basic_scan(void)
{
    /* Characterization values pinned 2026-11-23, change them only with an
       intended scoring change. */
    static const struct { uint8_t ch; double score; } want[] = {
        { 1, 32.183907 }, { 3, 56.0 }, { 6, 27.968750 },
        { 11, 40.454544 }, { 36, 30.535715 }, { 149, 30.410959 },
    };
    scan_buffer_t s;
    analysis_result_t r;
    build_basic_scan(&s);
    channel_analyzer_analyze(regdomain_lookup("CA", NULL), &s, &r);

    CHECK_EQ_INT(r.best_channel_2_4ghz, 10);
    CHECK_EQ_INT(r.best_channel_5ghz, 40);
    CHECK_NEAR(r.best_score_2_4ghz, 66.0, 1e-4);
    CHECK_NEAR(r.best_score_5ghz, 85.0, 1e-4);
    for (size_t i = 0; i < sizeof(want) / sizeof(want[0]); i++) {
        int idx = find_channel(&r, want[i].ch);
        CHECK(idx >= 0);
        if (idx >= 0) {
            CHECK_NEAR(r.channels[idx].score, want[i].score, 1e-4);
        }
    }
    CHECK_EQ_INT(total_aps(&r), 8);
}

int main(void)
{
    RUN(test_empty_scan_picks_first_bonus_channels);
    RUN(test_busy_1_and_6_recommends_11);
    RUN(test_regdomain_filters_channels);
    RUN(test_analyze_ignores_unknown_channels);
    RUN(test_analyze_off_grid_changes_nothing);
    RUN(test_analyze_unii4_ap_is_no_candidate);
    RUN(test_analyze_channel_14_still_overlaps);
    RUN(test_golden_basic_scan);
    RUN(test_connected_ap_excluded);
    RUN(test_analyze_off_table_link_keeps_neighbours);
    RUN(test_connected_ap_case_insensitive);
    RUN(test_guest_network_excluded);
    RUN(test_lookalike_on_other_channel_counts);
    RUN(test_same_oui_neighbour_counts);
    RUN(test_next_address_block_counts);
    RUN(test_router_other_band_excluded);
    RUN(test_router_other_band_out_of_overlap_penalty);
    RUN(test_disconnected_link_excludes_nothing);
    RUN(test_missed_publish_keeps_its_overruns);
    RUN(test_failed_cycle_emits_scan_failed);
    return test_finish();
}
