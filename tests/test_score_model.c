/** Tests for score model 2. */

#include "scan_parse.h"
#include "score_model.h"
#include "test.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

static void edge(uint16_t w, uint16_t off, int expect)
{
    CHECK_EQ_INT(score_edge_loss(w, off), expect);
}

static void test_edge_loss_20(void)
{
    const int want[] = {0, 1, 3, 7, 35, -1};

    for (uint16_t i = 0; i < 6; i++) {
        edge(20, (uint16_t)(5 * i), want[i]);
    }
}

static void edge_wide(uint16_t w)
{
    const uint16_t half = w / 2;

    edge(w, 0, 0);
    edge(w, (uint16_t)(half - 10), 0);
    edge(w, (uint16_t)(half - 5), 1);
    edge(w, half, 3);
    edge(w, (uint16_t)(half + 5), 7);
    edge(w, (uint16_t)(half + 10), 35);
    edge(w, (uint16_t)(half + 15), -1);
}

static void test_edge_loss_wide(void)
{
    edge(80, 0, 0);
    edge(80, 30, 0);
    edge(80, 35, 1);
    edge(80, 40, 3);
    edge(80, 45, 7);
    edge(80, 50, 35);
    edge(80, 55, -1);
    edge_wide(40);
    edge_wide(160);
}

/* The transmit mask, in dB, at offset x MHz from the centre. */
static double mask_db(double x, double w)
{
    x = fabs(x);
    if (x <= w / 2 - 1) {
        return 0;
    }
    if (x <= w / 2 + 1) {
        return -20 * (x - (w / 2 - 1)) / 2;
    }
    if (x <= w) {
        return -20 - 8 * (x - (w / 2 + 1)) / (w / 2 - 1);
    }
    if (x <= 1.5 * w) {
        return -28 - 12 * (x - w) / (w / 2);
    }
    return -40;
}

/* The mask's share that lands in the candidate's 20 MHz, in dB. */
static double mask_loss(double off, double w)
{
    const double dx = 0.01;
    double sum = 0;

    for (double x = off - 10 + dx / 2; x < off + 10; x += dx) {
        sum += pow(10, mask_db(x, w) / 10) * dx;
    }
    return 10 * log10(20 / sum);
}

static void test_edge_loss_matches_mask(void)
{
    const uint16_t widths[] = {20, 40, 80, 160};

    for (unsigned i = 0; i < 4; i++) {
        const uint16_t w = widths[i];

        for (uint16_t k = 0; k < 3; k++) {
            const uint16_t off = (uint16_t)(w / 2 - 5 + 5 * k);

            CHECK_NEAR(score_edge_loss(w, off), mask_loss(off, w), 1.0);
        }
    }
}

static void test_edge_loss_matches_villegas(void)
{
    const double paper[] = {0.55, 2.46, 6.60, 34.97};

    for (uint16_t i = 0; i < 4; i++) {
        CHECK_NEAR(score_edge_loss(20, (uint16_t)(5 * (i + 1))), paper[i], 1.0);
    }
}

static void test_edge_loss_channel_14(void)
{
    edge(20, 22, 35);
}

static void test_edge_loss_rounds_to_nearest_5(void)
{
    edge(20, 2, 0);
    edge(20, 3, 1);
    edge(20, 7, 1);
    edge(20, 8, 3);
    edge(20, 18, 35);
    edge(20, 23, -1);
}

static void test_edge_loss_odd_widths(void)
{
    const uint16_t widths[] = {0, 10, 25, 44, 200};
    const int want[] = {0, 1, 3, 7, 35, -1};

    for (unsigned i = 0; i < 5; i++) {
        for (uint16_t k = 0; k < 6; k++) {
            edge(widths[i], (uint16_t)(5 * k), want[k]);
        }
    }
}

static void test_width_loss(void)
{
    CHECK_EQ_INT(score_width_loss(0), 0);
    CHECK_EQ_INT(score_width_loss(25), 0);
    CHECK_EQ_INT(score_width_loss(200), 0);
    CHECK_EQ_INT(score_width_loss(20), 0);
    CHECK_EQ_INT(score_width_loss(40), 3);
    CHECK_EQ_INT(score_width_loss(80), 6);
    CHECK_EQ_INT(score_width_loss(160), 9);
}

static void on(score_radio_t r, uint16_t cand, score_group_t group, unsigned weight)
{
    uint8_t w = 0xA5;

    CHECK_EQ_INT(score_radio_on_channel(&r, cand, &w), group);
    CHECK_EQ_INT(w, weight);
}

static void test_same_group(void)
{
    on((score_radio_t){2437, 0, 0, -75}, 2437, SCORE_SAME, 15);
}

static void test_cover_5ghz(void)
{
    const score_radio_t r = {5180, 80, 5210, -60};
    const score_radio_t loud = {5180, 80, 5210, -40};

    on(r, 5220, SCORE_COVER, 24);
    on(r, 5180, SCORE_SAME, 30);
    on(r, 5260, SCORE_NONE, 0);
    on(loud, 5260, SCORE_OVERLAP, 9);
}

static void test_odd_width_radio_is_20(void)
{
    const score_radio_t r = {5180, 25, 5210, -60};

    on(r, 5220, SCORE_NONE, 0);
    on(r, 5180, SCORE_SAME, 30);
}

static void test_cover_other_widths(void)
{
    on((score_radio_t){5180, 40, 5190, -60}, 5200, SCORE_COVER, 27);
    on((score_radio_t){5180, 160, 5250, -60}, 5300, SCORE_COVER, 21);
}

static void test_cover_24_secondary_only(void)
{
    on((score_radio_t){2432, 40, 2422, -60}, 2412, SCORE_COVER, 27);
    on((score_radio_t){2432, 40, 2422, -60}, 2422, SCORE_OVERLAP, 27);

    const score_radio_t r = {2412, 40, 2422, -60};

    on(r, 2432, SCORE_COVER, 27);
    on(r, 2422, SCORE_OVERLAP, 27);
}

static void test_two_transmitters_larger_wins(void)
{
    on((score_radio_t){2412, 40, 2422, -60}, 2417, SCORE_OVERLAP, 29);
}

static void test_weight_ramp(void)
{
    const int8_t level[] = {-90, -89, -75, -60, -40};
    const unsigned want[] = {0, 1, 15, 30, 30};

    for (unsigned i = 0; i < 5; i++) {
        on((score_radio_t){5180, 20, 5180, level[i]}, 5180,
           want[i] ? SCORE_SAME : SCORE_NONE, want[i]);
    }
}

static void test_narrow_overlap_and_cover_guards(void)
{
    on((score_radio_t){2432, 0, 0, -73}, 2437, SCORE_OVERLAP, 16);
    on((score_radio_t){5180, 25, 5200, -40}, 5200, SCORE_OVERLAP, 15);
    on((score_radio_t){2412, 80, 2442, -40}, 2472, SCORE_OVERLAP, 30);
}

static void test_other_band_none(void)
{
    on((score_radio_t){4990, 20, 0, -40}, 5010, SCORE_NONE, 0);
    on((score_radio_t){5010, 20, 0, -40}, 4990, SCORE_NONE, 0);
    on((score_radio_t){2412, 0, 0, -40}, 5180, SCORE_NONE, 0);
    on((score_radio_t){5180, 0, 0, -40}, 2412, SCORE_NONE, 0);
}

static void test_score_curve(void)
{
    CHECK_EQ_INT(score_tenths_from_loads(0, 0, 0), 1000);
    CHECK_EQ_INT(score_tenths_from_loads(30, 0, 0), 583);
    CHECK_EQ_INT(score_tenths_from_loads(0, 24, 0), 636);
    CHECK_EQ_INT(score_tenths_from_loads(15, 24, 15), 406);
    CHECK_EQ_INT(score_tenths_from_loads(600, 0, 0), 65);
    CHECK_EQ_INT(score_tenths_from_loads(3000000, 0, 0), 0);
    CHECK_EQ_INT(score_tenths_from_loads(42, 0, 0), 500);
    CHECK_EQ_INT(score_tenths_from_loads(150, 0, 0), 219);          /* 218.75 */
    CHECK_EQ_INT(score_tenths_from_loads(0, 0, 30), 483);
    CHECK_EQ_INT(score_tenths_from_loads(12, 6, 10), 560);
}

static void test_score_tenths(void)
{
    /* L = 2 * (same + cover) + 3 * overlap, and the score is 8400 / (84 + L). */
    CHECK_EQ_INT(2 * 1 + 3 * 2638, 8000 - 84);
    CHECK_EQ_INT(score_tenths_from_loads(1, 0, 2638), 11);              /* 1.05 */
    CHECK_EQ_INT(score_tenths_from_loads(0, 1, 2638), 11);
    CHECK_EQ_INT(score_tenths_from_loads(118, 0, 0), 263);              /* 26.25 */
    CHECK(SCORE_HALF_LOAD == 1.4);
}

/** The score in points from the float formula, to check the integer one against. */
static double reference_score(uint32_t same, uint32_t cover, uint32_t overlap)
{
    const double load = (SCORE_OVERLAP_DEN * ((double)same + (double)cover) +
                         SCORE_OVERLAP_NUM * (double)overlap) /
                        (SCORE_OVERLAP_DEN * (double)SCORE_SPAN);

    return 100.0 / (1.0 + load / SCORE_HALF_LOAD);
}

static void test_score_tenths_sweep(void)
{
    long wrong = 0, far = 0;

    for (long l = 0; l <= 12000; l++) {
        /* Split L into numerators: 2 * same (or cover, on alternate steps) + 3 * overlap. */
        const uint32_t overlap = l % 2 ? 1u : 0u;
        const uint32_t half    = (uint32_t)((l - 3 * (long)overlap) / 2);
        const uint32_t same    = l % 4 < 2 ? half : 0u;
        const uint32_t cover   = half - same;

        if (l == 1) {
            continue;                                       /* not 2a + 3b */
        }
        const long    den  = 84 + l;
        const long    ref  = (2 * 84000L + den) / (2 * den);
        const int32_t got  = score_tenths_from_loads(same, cover, overlap);
        const double  real = reference_score(same, cover, overlap);

        wrong += got != ref;
        far += fabs((double)got / 10.0 - real) > 0.05 + 1e-4;
    }
    CHECK_EQ_INT(wrong, 0);
    CHECK_EQ_INT(far, 0);
}

static scan_buffer_t scan;

static void put(const char *bssid, uint16_t freq, int8_t dbm, uint16_t width, uint16_t center)
{
    scan_result_t *e = &scan.entries[scan.count++];

    memset(e, 0, sizeof(*e));
    snprintf(e->bssid, sizeof(e->bssid), "%s", bssid);
    e->freq_mhz       = freq;
    e->signal_dbm     = dbm;
    e->band           = scan_freq_to_band(freq);
    e->ies.width_mhz  = width;
    e->ies.center_mhz = center;
}

#define GROUP(r) score_group_radios(&scan, (r), sizeof(r) / sizeof((r)[0]))

static void put_distinct(unsigned i, int8_t dbm)
{
    char bssid[BSSID_STR_LEN];

    snprintf(bssid, sizeof(bssid), "02:00:00:00:%02x:00", i);
    put(bssid, 2412, dbm, 0, 0);
}

static void test_radios_one_block_once(void)
{
    score_radio_t r[4];

    memset(&scan, 0, sizeof(scan));
    put("02:00:00:00:00:23", 2462, -43, 0, 0);
    put("02:00:00:00:00:27", 2462, -44, 0, 0);
    CHECK_EQ_INT(GROUP(r), 1);
    CHECK_EQ_INT(r[0].level_dbm, -43);
    CHECK_EQ_INT(r[0].freq_mhz, 2462);
}

static void test_radios_first_octet_ignored(void)
{
    score_radio_t r[4];

    memset(&scan, 0, sizeof(scan));
    put("02:00:00:00:00:3d", 5745, -60, 0, 0);
    put("06:00:00:00:00:3d", 5745, -62, 0, 0);
    CHECK_EQ_INT(GROUP(r), 1);
}

static void test_radios_other_frequency_separate(void)
{
    score_radio_t r[4];

    memset(&scan, 0, sizeof(scan));
    put("02:00:00:00:00:23", 2462, -43, 0, 0);
    put("02:00:00:00:00:23", 5745, -60, 0, 0);
    CHECK_EQ_INT(GROUP(r), 2);
}

static void test_radios_frequency_separation_values(void)
{
    score_radio_t r[4];

    memset(&scan, 0, sizeof(scan));
    put("02:00:00:00:00:23", 5180, -50, 0, 0);
    put("02:00:00:00:00:24", 5200, -60, 0, 0);
    CHECK_EQ_INT(GROUP(r), 2);
    CHECK_EQ_INT(r[0].freq_mhz, 5180);
    CHECK_EQ_INT(r[0].level_dbm, -50);
    CHECK_EQ_INT(r[1].freq_mhz, 5200);
    CHECK_EQ_INT(r[1].level_dbm, -60);
}

static void test_radios_other_block_separate(void)
{
    score_radio_t r[4];

    memset(&scan, 0, sizeof(scan));
    put("02:00:00:00:00:2f", 2462, -43, 0, 0);
    put("02:00:00:00:00:30", 2462, -44, 0, 0);
    CHECK_EQ_INT(GROUP(r), 2);
}

static void test_radios_width_from_strongest_known(void)
{
    score_radio_t r[4];

    memset(&scan, 0, sizeof(scan));
    put("02:00:00:00:00:21", 5180, -50, 0, 0);
    put("02:00:00:00:00:22", 5180, -60, 80, 5210);
    put("02:00:00:00:00:23", 5180, -55, 40, 5190);
    CHECK_EQ_INT(GROUP(r), 1);
    CHECK_EQ_INT(r[0].level_dbm, -50);
    CHECK_EQ_INT(r[0].width_mhz, 40);
    CHECK_EQ_INT(r[0].center_mhz, 5190);
}

static void test_radios_width_survives_weaker_unknown(void)
{
    score_radio_t r[4];

    memset(&scan, 0, sizeof(scan));
    put("02:00:00:00:00:21", 5180, -55, 80, 5210);
    put("02:00:00:00:00:22", 5180, -50, 0, 0);
    CHECK_EQ_INT(GROUP(r), 1);
    CHECK_EQ_INT(r[0].level_dbm, -50);
    CHECK_EQ_INT(r[0].width_mhz, 80);
    CHECK_EQ_INT(r[0].center_mhz, 5210);
}

static void test_radios_level_from_later_member(void)
{
    score_radio_t r[4];

    memset(&scan, 0, sizeof(scan));
    put("02:00:00:00:00:21", 5180, -60, 0, 0);
    put("02:00:00:00:00:22", 5180, -43, 0, 0);
    CHECK_EQ_INT(GROUP(r), 1);
    CHECK_EQ_INT(r[0].level_dbm, -43);
}

static void test_radios_interleaved(void)
{
    score_radio_t r[4];

    memset(&scan, 0, sizeof(scan));
    put("02:00:00:00:00:21", 5180, -50, 0, 0);
    put("02:00:00:00:00:51", 5180, -70, 0, 0);
    put("02:00:00:00:00:22", 5180, -40, 0, 0);
    CHECK_EQ_INT(GROUP(r), 2);
    CHECK_EQ_INT(r[0].level_dbm, -40);
    CHECK_EQ_INT(r[1].level_dbm, -70);
}

/* The link's own BSSID on another 5 GHz frequency is same_router. A sibling there is not. */
static void router_scan(int excluded_first)
{
    memset(&scan, 0, sizeof(scan));
    scan.link.connected = 1;
    scan.link.freq_mhz  = 5180;
    snprintf(scan.link.bssid, sizeof(scan.link.bssid), "02:00:00:00:00:60");
    if (excluded_first) {
        put("02:00:00:00:00:60", 5765, -40, 80, 5775);
    }
    put("02:00:00:00:00:6c", 5765, -65, 0, 0);
    if (!excluded_first) {
        put("02:00:00:00:00:60", 5765, -40, 80, 5775);
    }
}

static void test_radios_excluded_entry_never_joins(void)
{
    score_radio_t r[4];

    for (int first = 0; first < 2; first++) {
        router_scan(first);
        CHECK_EQ_INT(scan_is_same_router(&scan.entries[first ? 0 : 1], &scan.link), 1);
        CHECK_EQ_INT(scan_is_same_router(&scan.entries[first ? 1 : 0], &scan.link), 0);
        CHECK_EQ_INT(GROUP(r), 1);
        CHECK_EQ_INT(r[0].level_dbm, -65);
        CHECK_EQ_INT(r[0].width_mhz, 0);
    }
}

static void test_radios_no_width_is_0(void)
{
    score_radio_t r[4];

    memset(&scan, 0, sizeof(scan));
    put("02:00:00:00:00:21", 5180, -50, 0, 0);
    CHECK_EQ_INT(GROUP(r), 1);
    CHECK_EQ_INT(r[0].width_mhz, 0);
    CHECK_EQ_INT(r[0].center_mhz, 0);
}

static void test_radios_equal_strength_order_free(void)
{
    score_radio_t r[4];

    for (int order = 0; order < 2; order++) {
        memset(&scan, 0, sizeof(scan));
        if (order) {
            put("02:00:00:00:00:21", 5180, -60, 20, 5180);
            put("02:00:00:00:00:22", 5180, -60, 80, 5210);
        } else {
            put("02:00:00:00:00:22", 5180, -60, 80, 5210);
            put("02:00:00:00:00:21", 5180, -60, 20, 5180);
        }
        CHECK_EQ_INT(GROUP(r), 1);
        CHECK_EQ_INT(r[0].width_mhz, 80);
        CHECK_EQ_INT(r[0].center_mhz, 5210);
    }
}

static void test_radios_equal_width_lower_centre(void)
{
    score_radio_t r[4];

    for (int order = 0; order < 2; order++) {
        memset(&scan, 0, sizeof(scan));
        put("02:00:00:00:00:21", 5180, -60, 40, order ? 5190 : 5170);
        put("02:00:00:00:00:22", 5180, -60, 40, order ? 5170 : 5190);
        CHECK_EQ_INT(GROUP(r), 1);
        CHECK_EQ_INT(r[0].center_mhz, 5170);
    }
}

static void test_radios_malformed_bssid_alone(void)
{
    score_radio_t r[4];

    memset(&scan, 0, sizeof(scan));
    put("zz", 2412, -50, 0, 0);
    put("", 2412, -51, 0, 0);
    CHECK_EQ_INT(GROUP(r), 2);

    memset(&scan, 0, sizeof(scan));
    put("zz", 2412, -50, 0, 0);
    put("zz", 2412, -51, 0, 0);
    CHECK_EQ_INT(GROUP(r), 2);
}

static void test_radios_skip_same_router_and_unknown_channel(void)
{
    score_radio_t r[4];

    memset(&scan, 0, sizeof(scan));
    scan.link.connected = 1;
    scan.link.freq_mhz  = 2462;
    snprintf(scan.link.bssid, sizeof(scan.link.bssid), "02:00:00:00:00:60");
    put("02:00:00:00:00:60", 2462, -40, 0, 0);
    put("06:00:00:00:00:61", 2462, -41, 0, 0);
    put("02:00:00:00:00:70", 2413, -50, 0, 0);
    put("02:00:00:00:00:80", 2437, -55, 0, 0);
    CHECK_EQ_INT(scan.entries[2].band, BAND_UNKNOWN);
    CHECK_EQ_INT(GROUP(r), 1);
    CHECK_EQ_INT(r[0].freq_mhz, 2437);
}

static void test_radios_not_connected_keeps_all(void)
{
    score_radio_t r[4];

    memset(&scan, 0, sizeof(scan));
    put("02:00:00:00:00:60", 2462, -40, 0, 0);
    CHECK_EQ_INT(GROUP(r), 1);
}

static void test_radios_count_clamped(void)
{
    static score_radio_t r[MAX_SCAN_RESULTS];

    memset(&scan, 0, sizeof(scan));
    for (unsigned i = 0; i < MAX_SCAN_RESULTS; i++) {
        put_distinct(i, -60);
    }
    scan.count = MAX_SCAN_RESULTS + 1;
    CHECK_EQ_INT(GROUP(r), MAX_SCAN_RESULTS);
}

static void test_radios_last_slot_of_full_scan(void)
{
    static score_radio_t r[MAX_SCAN_RESULTS];

    memset(&scan, 0, sizeof(scan));
    put("02:00:00:00:00:10", 2412, -70, 0, 0);
    for (unsigned i = 1; i < MAX_SCAN_RESULTS - 1; i++) {
        put_distinct(i, -60);
    }
    put("02:00:00:00:00:11", 2412, -40, 80, 2422);
    CHECK_EQ_INT(scan.count, MAX_SCAN_RESULTS);
    CHECK_EQ_INT(GROUP(r), MAX_SCAN_RESULTS - 1);
    CHECK_EQ_INT(r[0].level_dbm, -40);
    CHECK_EQ_INT(r[0].width_mhz, 80);
    CHECK_EQ_INT(r[0].center_mhz, 2422);
}

static void test_radios_stronger_width_beats_weaker_wider(void)
{
    score_radio_t r[4];

    memset(&scan, 0, sizeof(scan));
    put("02:00:00:00:00:21", 5180, -50, 20, 5180);
    put("02:00:00:00:00:22", 5180, -60, 80, 5210);
    CHECK_EQ_INT(GROUP(r), 1);
    CHECK_EQ_INT(r[0].width_mhz, 20);
    CHECK_EQ_INT(r[0].center_mhz, 5180);
}

static void test_radios_middle_bytes_matter(void)
{
    score_radio_t r[4];

    memset(&scan, 0, sizeof(scan));
    put("02:00:00:00:00:23", 2462, -50, 0, 0);
    put("02:00:00:00:01:23", 2462, -50, 0, 0);
    CHECK_EQ_INT(GROUP(r), 2);
}

static void test_radios_frequency_keeps_width_apart(void)
{
    score_radio_t r[4];

    memset(&scan, 0, sizeof(scan));
    put("02:00:00:00:00:23", 5180, -70, 0, 0);
    put("02:00:00:00:00:24", 5200, -40, 40, 5190);
    CHECK_EQ_INT(GROUP(r), 2);
    CHECK_EQ_INT(r[0].freq_mhz, 5180);
    CHECK_EQ_INT(r[0].level_dbm, -70);
    CHECK_EQ_INT(r[0].width_mhz, 0);
}

static void test_radios_max_caps_output(void)
{
    score_radio_t r[2];

    memset(&scan, 0, sizeof(scan));
    put("02:00:00:00:00:10", 2412, -40, 0, 0);
    put("02:00:00:00:00:20", 2412, -41, 0, 0);
    put("02:00:00:00:00:30", 2412, -42, 0, 0);
    CHECK_EQ_INT(score_group_radios(&scan, r, 2), 2);
    CHECK_EQ_INT(score_group_radios(&scan, r, 0), 0);
}

static void connect_link(const char *bssid, uint16_t freq)
{
    scan.link.connected = 1;
    scan.link.freq_mhz  = freq;
    snprintf(scan.link.bssid, sizeof(scan.link.bssid), "%s", bssid);
}

static void test_router_radio_5ghz(void)
{
    score_radio_t r = { .freq_mhz = 1, .width_mhz = 2, .center_mhz = 3, .level_dbm = 4 };

    memset(&scan, 0, sizeof(scan));
    connect_link("02:00:00:00:0a:10", 5765);
    put("02:00:00:00:0a:10", 5765, -50, 0, 0);
    put("02:00:00:00:0a:12", 5765, -55, 80, 5775);
    CHECK_EQ_INT(score_router_radio_5ghz(&scan, &r), 1);
    CHECK_EQ_INT(r.freq_mhz, 5765);
    CHECK_EQ_INT(r.level_dbm, -50);
    CHECK_EQ_INT(r.width_mhz, 80);
    CHECK_EQ_INT(r.center_mhz, 5775);

    memset(&scan, 0, sizeof(scan));
    connect_link("02:00:00:00:0a:10", 2437);
    put("02:00:00:00:0a:11", 5180, -60, 80, 5210);
    put("02:00:00:00:0a:12", 5745, -50, 40, 5755);
    CHECK_EQ_INT(score_router_radio_5ghz(&scan, &r), 1);
    CHECK_EQ_INT(r.freq_mhz, 5745);
    CHECK_EQ_INT(r.level_dbm, -50);
    CHECK_EQ_INT(r.width_mhz, 40);
    CHECK_EQ_INT(r.center_mhz, 5755);
}

static void check_radio(score_radio_t *r, uint16_t freq, int8_t level, uint16_t width,
                        uint16_t center)
{
    CHECK_EQ_INT(score_router_radio_5ghz(&scan, r), 1);
    CHECK_EQ_INT(r->freq_mhz, freq);
    CHECK_EQ_INT(r->level_dbm, level);
    CHECK_EQ_INT(r->width_mhz, width);
    CHECK_EQ_INT(r->center_mhz, center);
}

static void test_router_radio_5ghz_none(void)
{
    score_radio_t r = { .freq_mhz = 1, .width_mhz = 2, .center_mhz = 3, .level_dbm = 4 };

    memset(&scan, 0, sizeof(scan));
    connect_link("02:00:00:00:0a:10", 2437);
    scan.link.connected = 0;
    put("02:00:00:00:0a:11", 5765, -50, 80, 5775);
    CHECK_EQ_INT(score_router_radio_5ghz(&scan, &r), 0);

    memset(&scan, 0, sizeof(scan));
    connect_link("02:00:00:00:0a:10", 2437);
    put("02:00:00:00:0b:10", 5765, -50, 80, 5775);
    CHECK_EQ_INT(score_router_radio_5ghz(&scan, &r), 0);
    CHECK_EQ_INT(r.freq_mhz, 1);
    CHECK_EQ_INT(r.width_mhz, 2);
    CHECK_EQ_INT(r.center_mhz, 3);
    CHECK_EQ_INT(r.level_dbm, 4);
}

static void test_router_radio_5ghz_skips_2ghz(void)
{
    score_radio_t r;

    memset(&scan, 0, sizeof(scan));
    connect_link("02:00:00:00:0a:10", 2437);
    put("02:00:00:00:0a:10", 2437, -35, 20, 2437);
    put("02:00:00:00:0a:11", 5260, -50, 80, 5290);
    check_radio(&r, 5260, -50, 80, 5290);
}

static void test_router_radio_5ghz_lead(void)
{
    score_radio_t r;

    memset(&scan, 0, sizeof(scan));
    connect_link("02:00:00:00:0a:10", 2437);
    put("02:00:00:00:0a:11", 5745, -50, 40, 5755);
    put("02:00:00:00:0a:12", 5180, -60, 80, 5210);
    check_radio(&r, 5745, -50, 40, 5755);

    memset(&scan, 0, sizeof(scan));
    connect_link("02:00:00:00:0a:10", 2437);
    put("02:00:00:00:0a:11", 5745, -50, 40, 5755);
    put("02:00:00:00:0a:12", 5180, -50, 80, 5210);
    check_radio(&r, 5180, -50, 80, 5210);

    memset(&scan, 0, sizeof(scan));
    connect_link("02:00:00:00:0a:10", 2437);
    put("02:00:00:00:0a:12", 5180, -50, 80, 5210);
    put("02:00:00:00:0a:11", 5745, -50, 40, 5755);
    check_radio(&r, 5180, -50, 80, 5210);
}

static void test_router_radio_5ghz_second_pass_filters(void)
{
    score_radio_t r;

    memset(&scan, 0, sizeof(scan));
    connect_link("02:00:00:00:0a:10", 2437);
    put("02:00:00:00:0a:11", 5180, -50, 0, 0);
    put("02:00:00:00:0a:12", 5745, -60, 40, 5755);
    put("02:00:00:00:0b:10", 5180, -40, 40, 5190);
    check_radio(&r, 5180, -50, 0, 0);
}

static void test_router_radio_5ghz_known_widths(void)
{
    score_radio_t r;

    for (int order = 0; order < 2; order++) {
        memset(&scan, 0, sizeof(scan));
        connect_link("02:00:00:00:0a:10", 2437);
        if (order) {
            put("02:00:00:00:0a:12", 5180, -60, 80, 5210);
        }
        put("02:00:00:00:0a:11", 5180, -50, 40, 5190);
        if (!order) {
            put("02:00:00:00:0a:12", 5180, -60, 80, 5210);
        }
        check_radio(&r, 5180, -50, 40, 5190);
    }
}

static void test_router_radio_5ghz_equal_level_widths(void)
{
    score_radio_t r;

    for (int order = 0; order < 2; order++) {
        memset(&scan, 0, sizeof(scan));
        connect_link("02:00:00:00:0a:10", 2437);
        if (order) {
            put("02:00:00:00:0a:12", 5180, -50, 80, 5210);
        }
        put("02:00:00:00:0a:11", 5180, -50, 40, 5190);
        if (!order) {
            put("02:00:00:00:0a:12", 5180, -50, 80, 5210);
        }
        check_radio(&r, 5180, -50, 80, 5210);
    }
}

static void test_router_radio_5ghz_equal_level_lower_is_narrower(void)
{
    score_radio_t r;

    for (int order = 0; order < 2; order++) {
        memset(&scan, 0, sizeof(scan));
        connect_link("02:00:00:00:0a:10", 2437);
        if (order) {
            put("02:00:00:00:0a:12", 5745, -50, 80, 5775);
        }
        put("02:00:00:00:0a:11", 5180, -50, 40, 5190);
        if (!order) {
            put("02:00:00:00:0a:12", 5745, -50, 80, 5775);
        }
        check_radio(&r, 5180, -50, 40, 5190);
    }
}

static void test_router_radio_5ghz_unknown_frequency(void)
{
    score_radio_t r;

    memset(&scan, 0, sizeof(scan));
    connect_link("02:00:00:00:0a:10", 2437);
    put("02:00:00:00:0a:12", 5181, -40, 80, 5211);
    scan.entries[0].band = BAND_UNKNOWN;
    put("02:00:00:00:0a:11", 5180, -50, 80, 5210);
    check_radio(&r, 5180, -50, 80, 5210);
}

static void test_router_radio_5ghz_count_clamped(void)
{
    score_radio_t r;

    memset(&scan, 0, sizeof(scan));
    connect_link("02:00:00:00:0a:10", 2437);
    for (unsigned i = 0; i < MAX_SCAN_RESULTS - 1; i++) {
        put_distinct(i, -60);
    }
    put("02:00:00:00:0a:11", 5180, -50, 80, 5210);
    scan.count = MAX_SCAN_RESULTS + 5;
    check_radio(&r, 5180, -50, 80, 5210);
}

int main(void)
{
    RUN(test_edge_loss_20);
    RUN(test_edge_loss_wide);
    RUN(test_edge_loss_matches_mask);
    RUN(test_edge_loss_matches_villegas);
    RUN(test_edge_loss_channel_14);
    RUN(test_edge_loss_rounds_to_nearest_5);
    RUN(test_edge_loss_odd_widths);
    RUN(test_width_loss);
    RUN(test_same_group);
    RUN(test_cover_5ghz);
    RUN(test_odd_width_radio_is_20);
    RUN(test_cover_other_widths);
    RUN(test_cover_24_secondary_only);
    RUN(test_two_transmitters_larger_wins);
    RUN(test_weight_ramp);
    RUN(test_narrow_overlap_and_cover_guards);
    RUN(test_other_band_none);
    RUN(test_score_curve);
    RUN(test_score_tenths);
    RUN(test_score_tenths_sweep);
    RUN(test_radios_one_block_once);
    RUN(test_radios_first_octet_ignored);
    RUN(test_radios_other_frequency_separate);
    RUN(test_radios_other_block_separate);
    RUN(test_radios_width_from_strongest_known);
    RUN(test_radios_width_survives_weaker_unknown);
    RUN(test_radios_level_from_later_member);
    RUN(test_radios_interleaved);
    RUN(test_radios_excluded_entry_never_joins);
    RUN(test_radios_frequency_separation_values);
    RUN(test_radios_no_width_is_0);
    RUN(test_radios_equal_strength_order_free);
    RUN(test_radios_equal_width_lower_centre);
    RUN(test_radios_malformed_bssid_alone);
    RUN(test_radios_skip_same_router_and_unknown_channel);
    RUN(test_radios_not_connected_keeps_all);
    RUN(test_radios_max_caps_output);
    RUN(test_radios_count_clamped);
    RUN(test_radios_last_slot_of_full_scan);
    RUN(test_radios_stronger_width_beats_weaker_wider);
    RUN(test_radios_middle_bytes_matter);
    RUN(test_radios_frequency_keeps_width_apart);
    RUN(test_router_radio_5ghz);
    RUN(test_router_radio_5ghz_none);
    RUN(test_router_radio_5ghz_skips_2ghz);
    RUN(test_router_radio_5ghz_lead);
    RUN(test_router_radio_5ghz_second_pass_filters);
    RUN(test_router_radio_5ghz_known_widths);
    RUN(test_router_radio_5ghz_equal_level_widths);
    RUN(test_router_radio_5ghz_equal_level_lower_is_narrower);
    RUN(test_router_radio_5ghz_unknown_frequency);
    RUN(test_router_radio_5ghz_count_clamped);
    return test_finish();
}
