#include "channel_pick.h"
#include "channel_table.h"
#include "score_model.h"
#include "test.h"

#include <stdio.h>
#include <string.h>

static analysis_result_t r;
static const pick_width_t W80 = { 80, 1, 0 };

static void reset(void)
{
    memset(&r, 0, sizeof(r));
}

static void add(uint8_t ch, int32_t tenths)
{
    channel_metric_t *m = &r.channels[r.channel_count++];

    m->channel_number = ch;
    m->band           = ch <= 14 ? BAND_2_4_GHZ : BAND_5_GHZ;
    m->score_tenths   = tenths;
}

static void add_5(const uint8_t *chs, size_t n, int32_t tenths)
{
    for (size_t i = 0; i < n; i++) {
        add(chs[i], tenths);
    }
}

static const uint8_t ca_5[] = { 36, 40, 44, 48, 52, 56, 60, 64, 100, 104, 108, 112, 116, 132,
                                136, 140, 144, 149, 153, 157, 161, 165 };

static void add_ca(void)
{
    add_5(ca_5, sizeof(ca_5), 1000);
}

static channel_metric_t *ch_of(uint8_t ch)
{
    static channel_metric_t none;

    for (size_t i = 0; i < r.channel_count; i++) {
        if (r.channels[i].channel_number == ch) {
            return &r.channels[i];
        }
    }
    CHECK(0);
    return &none;
}

static void pick(void)
{
    channel_pick(&r, &W80, NULL, 0);
}

static void check_pick(uint8_t ch, int32_t tenths, uint16_t width, int radar, uint8_t radar_ch)
{
    CHECK_EQ_INT(r.best_channel_5ghz, ch);
    CHECK_EQ_INT(r.best_tenths_5ghz, tenths);
    CHECK_EQ_INT(r.width_5ghz, width);
    CHECK_EQ_INT(r.radar_5ghz, radar);
    CHECK_EQ_INT(r.radar_channel_5ghz, radar_ch);
}

static void test_rules_by_channel(void)
{
    static const struct { uint8_t ch; pick_rule_t rule; } want[] = {
        { 1, PICK_RULE_NONE }, { 3, PICK_RULE_NOT_1_6_11 }, { 6, PICK_RULE_NONE },
        { 36, PICK_RULE_NONE }, { 52, PICK_RULE_RADAR }, { 144, PICK_RULE_RADAR },
        { 149, PICK_RULE_NONE },
    };

    reset();
    for (size_t i = 0; i < sizeof(want) / sizeof(want[0]); i++) {
        add(want[i].ch, 1000);
        r.channels[i].pick_rule = 7;
    }
    pick();
    for (size_t i = 0; i < sizeof(want) / sizeof(want[0]); i++) {
        CHECK_EQ_INT(r.channels[i].pick_rule, want[i].rule);
    }
}

static void test_24_only_1_6_11(void)
{
    reset();
    add(1, 894);
    add(3, 933);
    add(6, 894);
    add(11, 894);
    pick();
    CHECK_EQ_INT(r.best_channel_2_4ghz, 1);
    CHECK_EQ_INT(r.best_tenths_2_4ghz, 894);
}

static void test_24_without_1_6_11_takes_any(void)
{
    reset();
    add(2, 900);
    add(3, 950);
    add(4, 950);
    pick();
    CHECK_EQ_INT(r.best_channel_2_4ghz, 3);
    CHECK_EQ_INT(r.best_tenths_2_4ghz, 950);
    CHECK_EQ_INT(r.channels[1].pick_rule, PICK_RULE_NOT_1_6_11);
}

static void test_5_skips_radar(void)
{
    reset();
    add(36, 583);
    add(52, 1000);
    add(149, 583);
    pick();
    CHECK_EQ_INT(r.best_channel_5ghz, 36);
    CHECK_EQ_INT(r.best_tenths_5ghz, 583);
}

static void test_5_only_radar_takes_radar(void)
{
    reset();
    add(52, 900);
    add(56, 950);
    pick();
    CHECK_EQ_INT(r.best_channel_5ghz, 56);
    CHECK_EQ_INT(r.best_tenths_5ghz, 900);
    CHECK_EQ_INT(r.channels[1].pick_rule, PICK_RULE_RADAR);
}

static void test_no_channels(void)
{
    reset();
    r.best_channel_2_4ghz = 6;
    r.best_channel_5ghz   = 36;
    pick();
    CHECK_EQ_INT(r.best_channel_2_4ghz, 0);
    CHECK_EQ_INT(r.best_channel_5ghz, 0);
}

static void test_pick_halves_the_width(void)
{
    static const uint8_t chs[] = { 36, 40, 149 };

    reset();
    add_5(chs, sizeof(chs), 1000);
    pick();
    check_pick(36, 1000, 40, 0, 0);
    CHECK_EQ_INT(r.width_5ghz_assumed, 1);
    CHECK_EQ_INT(ch_of(36)->wide_tenths, 1000);
    CHECK_EQ_INT(ch_of(149)->wide_tenths, WIDE_NONE);
}

static void test_pick_only_radar(void)
{
    static const uint8_t chs[] = { 52, 56, 60, 64 };

    reset();
    add_5(chs, sizeof(chs), 1000);
    pick();
    check_pick(52, 1000, 80, 1, 52);
    CHECK_EQ_INT(r.radar_tenths_5ghz, 1000);
}

static void test_pick_20_before_radar(void)
{
    static const uint8_t chs[] = { 36, 52, 56, 60, 64 };

    reset();
    add_5(chs, sizeof(chs), 1000);
    pick();
    check_pick(36, 1000, 20, 0, 52);
}

static void test_wide_is_the_lowest_piece(void)
{
    static const uint8_t upper[] = { 149, 153, 157, 161 };

    reset();
    add(36, 900);
    add(40, 800);
    add(44, 700);
    add(48, 950);
    add_5(upper, sizeof(upper), 600);
    pick();
    for (uint8_t ch = 36; ch <= 48; ch += 4) {
        CHECK_EQ_INT(ch_of(ch)->wide_tenths, 700);
    }
    CHECK_EQ_INT(ch_of(149)->wide_tenths, 600);
    check_pick(48, 700, 80, 0, 0);
}

static const score_radio_t wide_on_36 = { 5180, 80, 5210, -60 };

static void add_secondary_case(void)
{
    reset();
    add(36, 700);
    add(40, 800);
    add(44, 700);
    add(48, 700);
}

static void test_secondary_is_passed_over(void)
{
    add_secondary_case();
    channel_pick(&r, &W80, &wide_on_36, 1);
    check_pick(36, 700, 80, 0, 0);
}

static void test_secondary_with_an_ap_counts(void)
{
    add_secondary_case();
    ch_of(40)->ap_count = 1;
    channel_pick(&r, &W80, &wide_on_36, 1);
    check_pick(40, 700, 80, 0, 0);
}

static void test_secondary_outside_the_candidates(void)
{
    static const score_radio_t radios[] = {
        { 5825, 40, 5835, -50 }, { 5865, 80, 5895, -50 }, { 5000, 80, 5030, -50 },
    };

    reset();
    add_ca();
    for (uint8_t ch = 36; ch <= 48; ch += 4) {
        ch_of(ch)->score_tenths = 500;
    }
    for (uint8_t ch = 149; ch <= 157; ch += 4) {
        ch_of(ch)->score_tenths = 900;
    }
    channel_pick(&r, &W80, radios, sizeof(radios) / sizeof(radios[0]));
    check_pick(161, 900, 80, 0, 52);
}

static void test_secondary_of_an_upper_channel_radio(void)
{
    static const score_radio_t wide_on_40 = { 5200, 80, 5210, -60 };

    add_secondary_case();
    ch_of(36)->score_tenths = 800;
    ch_of(40)->score_tenths = 700;
    channel_pick(&r, &W80, &wide_on_40, 1);
    check_pick(40, 700, 80, 0, 0);
}

static void test_radar_pick_passes_over_a_secondary(void)
{
    static const score_radio_t wide_on_56 = { 5280, 80, 5290, -60 };
    static const uint8_t       chs[] = { 36, 40, 44, 48, 52, 56, 60, 64 };

    reset();
    add_5(chs, sizeof(chs), 1000);
    ch_of(56)->ap_count = 1;
    channel_pick(&r, &W80, &wide_on_56, 1);
    check_pick(36, 1000, 80, 0, 56);
    CHECK_EQ_INT(r.radar_tenths_5ghz, 1000);
}

static void test_radar_ranks_before_the_20mhz_score(void)
{
    static const pick_width_t w = { 80, 0, 1 };
    static const uint8_t      chs[] = { 36, 40, 44, 48, 52, 56, 60, 64 };

    reset();
    add_5(chs, sizeof(chs), 700);
    ch_of(56)->score_tenths = 900;
    channel_pick(&r, &w, NULL, 0);
    check_pick(36, 700, 80, 1, 56);
}

static void test_restart_at_the_routers_width(void)
{
    static const pick_width_t w = { 40, 0, 0 };

    reset();
    add(52, 500);
    add(56, 900);
    add(60, 700);
    add(64, 700);
    channel_pick(&r, &w, NULL, 0);
    check_pick(60, 700, 40, 1, 60);
}

static void test_radar_ranks_after_equal_blocks(void)
{
    static const pick_width_t w = { 80, 0, 1 };

    reset();
    add_ca();
    for (uint8_t ch = 36; ch <= 48; ch += 4) {
        ch_of(ch)->score_tenths = 500;
    }
    channel_pick(&r, &w, NULL, 0);
    check_pick(149, 1000, 80, 1, 52);
    CHECK_EQ_INT(r.width_5ghz_assumed, 0);
}

static void test_radar_wins_when_better(void)
{
    static const pick_width_t w = { 80, 0, 1 };

    reset();
    add_ca();
    for (uint8_t ch = 36; ch <= 48; ch += 4) {
        ch_of(ch)->score_tenths = 500;
    }
    for (uint8_t ch = 149; ch <= 161; ch += 4) {
        ch_of(ch)->score_tenths = 500;
    }
    channel_pick(&r, &w, NULL, 0);
    check_pick(52, 1000, 80, 1, 52);
    CHECK_EQ_INT(r.radar_tenths_5ghz, 1000);
}

static void test_radar_rule_follows_the_width(void)
{
    static const pick_width_t w = { 160, 0, 0 };

    reset();
    add_ca();
    channel_pick(&r, &w, NULL, 0);
    check_pick(36, 1000, 80, 0, 52);
    CHECK_EQ_INT(ch_of(36)->pick_rule, PICK_RULE_NONE);
}

static void test_no_5ghz_channels(void)
{
    reset();
    add(1, 1000);
    add(6, 1000);
    add(11, 1000);
    pick();
    check_pick(0, 0, 80, 0, 0);
    CHECK_EQ_INT(r.width_5ghz_assumed, 1);
    CHECK_EQ_INT(r.best_channel_2_4ghz, 1);

    static const pick_width_t w = { 80, 0, 1 };

    channel_pick(&r, &w, NULL, 0);
    check_pick(0, 0, 80, 1, 0);
    CHECK_EQ_INT(r.width_5ghz_assumed, 0);
}

static void test_24_wide_is_the_score(void)
{
    reset();
    add(1, 894);
    add(6, 700);
    pick();
    CHECK_EQ_INT(ch_of(1)->wide_tenths, 894);
    CHECK_EQ_INT(ch_of(6)->wide_tenths, 700);
}

static void check_block(uint8_t ch, uint16_t w, const uint8_t *want, size_t n)
{
    uint8_t got[CHANNEL_BLOCK_MAX];

    CHECK_EQ_INT(channel_table_block(ch, w, got), n);
    for (size_t i = 0; i < n; i++) {
        CHECK_EQ_INT(got[i], want[i]);
    }
}

static void test_blocks(void)
{
    static const uint8_t b36[] = { 36 }, b48_40[] = { 44, 48 }, b36_80[] = { 36, 40, 44, 48 },
                         b144[] = { 132, 136, 140, 144 }, b116[] = { 116, 120, 124, 128 },
                         b165_40[] = { 165, 169 }, b165_80[] = { 165, 169, 173, 177 },
                         b60_160[] = { 36, 40, 44, 48, 52, 56, 60, 64 },
                         b149_160[] = { 149, 153, 157, 161, 165, 169, 173, 177 };

    check_block(36, 20, b36, 1);
    check_block(48, 40, b48_40, 2);
    check_block(36, 80, b36_80, 4);
    check_block(144, 80, b144, 4);
    check_block(116, 80, b116, 4);
    check_block(165, 40, b165_40, 2);
    check_block(165, 80, b165_80, 4);
    check_block(60, 160, b60_160, 8);
    check_block(149, 160, b149_160, 8);
    check_block(132, 160, NULL, 0);
    check_block(6, 20, NULL, 0);
    check_block(38, 40, NULL, 0);
    check_block(36, 30, NULL, 0);
    check_block(0, 20, NULL, 0);
}

static const uint8_t starts_40[]  = { 36, 44, 52, 60, 100, 108, 116, 124, 132, 140, 149, 157,
                                      165, 173 };
static const uint8_t starts_80[]  = { 36, 52, 100, 116, 132, 149, 165 };
static const uint8_t starts_160[] = { 36, 100, 149 };

static void check_starts(const uint8_t *starts, size_t count, uint16_t width)
{
    const size_t len = width / 20u;

    for (size_t i = 0; i < count; i++) {
        uint8_t want[CHANNEL_BLOCK_MAX];

        for (size_t k = 0; k < len; k++) {
            want[k] = (uint8_t)(starts[i] + 4 * k);
        }
        check_block(want[0], width, want, len);
        check_block(want[len - 1], width, want, len);
    }
}

static void test_block_starts(void)
{
    static const uint8_t b132[] = { 132, 136, 140, 144 }, b173[] = { 173, 177 },
                         b149_160[] = { 149, 153, 157, 161, 165, 169, 173, 177 },
                         b36_80[] = { 36, 40, 44, 48 }, b44_40[] = { 44, 48 };

    check_starts(starts_40, sizeof(starts_40), 40);
    check_starts(starts_80, sizeof(starts_80), 80);
    check_starts(starts_160, sizeof(starts_160), 160);
    check_block(144, 80, b132, 4);
    check_block(177, 40, b173, 2);
    for (uint8_t ch = 132; ch <= 144; ch += 4) {
        check_block(ch, 160, NULL, 0);
    }
    check_block(165, 160, b149_160, 8);
    check_block(40, 80, b36_80, 4);
    check_block(48, 40, b44_40, 2);
}

static int in_a_block(const uint8_t *starts, size_t count, uint8_t ch, size_t len)
{
    for (size_t i = 0; i < count; i++) {
        if (ch >= starts[i] && ch < starts[i] + 4 * len) {
            return 1;
        }
    }
    return 0;
}

static void test_blocks_cover_the_table(void)
{
    for (size_t i = 0; i < channel_table_5_count; i++) {
        const uint8_t ch = channel_table_5[i].channel_number;
        const struct { uint16_t w; const uint8_t *starts; size_t count; } cases[] = {
            { 40, starts_40, sizeof(starts_40) },
            { 80, starts_80, sizeof(starts_80) },
            { 160, starts_160, sizeof(starts_160) },
        };
        uint8_t b[CHANNEL_BLOCK_MAX];

        CHECK_EQ_INT(channel_table_block(ch, 20, b), 1);
        CHECK_EQ_INT(b[0], ch);
        for (size_t c = 0; c < 3; c++) {
            const size_t len = cases[c].w / 20u;
            const size_t n   = channel_table_block(ch, cases[c].w, b);
            int          has = 0;

            CHECK_EQ_INT(n, in_a_block(cases[c].starts, cases[c].count, ch, len) ? len : 0);
            for (size_t k = 0; k < n; k++) {
                int row = 0;

                has |= b[k] == ch;
                CHECK(k == 0 || b[k] == b[k - 1] + 4);
                for (size_t t = 0; t < channel_table_5_count; t++) {
                    row |= channel_table_5[t].channel_number == b[k];
                }
                CHECK(row);
            }
            CHECK(n == 0 || has);
            if (n) {
                uint8_t first[CHANNEL_BLOCK_MAX];

                CHECK_EQ_INT(channel_table_block(b[0], cases[c].w, first), n);
                CHECK(memcmp(first, b, n) == 0);
            }
        }
    }
}

static scan_buffer_t scan;

static void link_at(uint16_t freq)
{
    memset(&scan, 0, sizeof(scan));
    scan.link.connected = 1;
    scan.link.freq_mhz  = freq;
    snprintf(scan.link.bssid, sizeof(scan.link.bssid), "02:00:00:00:0a:10");
}

static void put(const char *bssid, uint16_t freq, int8_t dbm, uint16_t width, uint16_t center)
{
    scan_result_t *e = &scan.entries[scan.count++];

    snprintf(e->bssid, sizeof(e->bssid), "%s", bssid);
    e->freq_mhz       = freq;
    e->signal_dbm     = dbm;
    e->band           = freq < 3000 ? BAND_2_4_GHZ : BAND_5_GHZ;
    e->ies.width_mhz  = width;
    e->ies.center_mhz = center;
}

static void check_width(uint16_t width, int assumed, int radar_ok)
{
    const pick_width_t w = pick_router_width(&scan);

    CHECK_EQ_INT(w.width_mhz, width);
    CHECK_EQ_INT(w.assumed, assumed);
    CHECK_EQ_INT(w.radar_ok, radar_ok);
}

static void test_router_width_not_connected(void)
{
    link_at(2437);
    scan.link.connected = 0;
    put("02:00:00:00:0a:11", 5765, -50, 80, 5775);
    check_width(80, 1, 0);
}

static void test_router_width_read(void)
{
    link_at(2437);
    put("02:00:00:00:0a:11", 5765, -50, 80, 5775);
    check_width(80, 0, 0);
    link_at(2437);
    put("02:00:00:00:0a:11", 5765, -50, 40, 5755);
    check_width(40, 0, 0);
    link_at(2437);
    put("02:00:00:00:0a:11", 5765, -50, 20, 5765);
    check_width(20, 0, 0);
}

static void test_router_width_unusable(void)
{
    link_at(2437);
    put("02:00:00:00:0a:11", 5765, -50, 0, 0);
    check_width(80, 1, 0);
    link_at(2437);
    put("02:00:00:00:0a:11", 5765, -50, 320, 5765);
    check_width(80, 1, 0);
    link_at(2437);
    put("02:00:00:00:0b:10", 5765, -50, 40, 5755);
    check_width(80, 1, 0);
}

static void test_router_width_guest_has_the_width(void)
{
    link_at(5765);
    put("02:00:00:00:0a:10", 5765, -50, 0, 0);
    put("02:00:00:00:0a:12", 5765, -55, 80, 5775);
    check_width(80, 0, 0);
}

static void test_router_width_strongest_radio(void)
{
    link_at(2437);
    put("02:00:00:00:0a:11", 5180, -60, 80, 5210);
    put("02:00:00:00:0a:12", 5745, -50, 40, 5755);
    check_width(40, 0, 0);
}

static void test_router_width_radar(void)
{
    link_at(2437);
    put("02:00:00:00:0a:11", 5260, -50, 80, 5290);
    check_width(80, 0, 1);
    link_at(2437);
    put("02:00:00:00:0a:11", 5180, -50, 160, 5250);
    check_width(160, 0, 1);
    link_at(2437);
    put("02:00:00:00:0a:11", 5500, -50, 0, 0);
    check_width(80, 1, 1);
}

static void test_router_width_link_on_radar_unseen(void)
{
    link_at(5260);
    put("02:00:00:00:0b:10", 5260, -50, 80, 5290);
    check_width(80, 1, 1);
}

static void test_router_width_link_on_36_unseen(void)
{
    link_at(5180);
    put("02:00:00:00:0b:10", 5180, -50, 80, 5210);
    check_width(80, 1, 0);
}

static void test_router_width_radar_main_without_block(void)
{
    static const uint16_t freqs[] = { 5660, 5680, 5700, 5720 };

    for (size_t i = 0; i < 4; i++) {
        link_at(2437);
        put("02:00:00:00:0a:11", freqs[i], -50, 160, 5690);
        check_width(160, 0, 1);
    }
}

static void test_router_width_radar_uses_the_read_width(void)
{
    static const struct { uint16_t w, center; } cases[] = { { 80, 5210 }, { 40, 5190 },
                                                            { 20, 5180 } };

    for (size_t i = 0; i < 3; i++) {
        link_at(2437);
        put("02:00:00:00:0a:11", 5180, -50, cases[i].w, cases[i].center);
        check_width(cases[i].w, 0, 0);
    }
}

static void test_router_width_not_connected_on_radar(void)
{
    link_at(5260);
    scan.link.connected = 0;
    check_width(80, 1, 0);
}

static void test_router_width_radio_beats_link(void)
{
    link_at(5180);
    put("02:00:00:00:0a:10", 5180, -50, 160, 5250);
    check_width(160, 0, 1);
}

static void test_router_width_ignores_the_links_own_bss(void)
{
    link_at(2437);
    put("02:00:00:00:0a:10", 2437, -35, 20, 2437);
    put("02:00:00:00:0a:11", 5260, -50, 80, 5290);
    check_width(80, 0, 1);
}

static void test_router_width_sibling_and_neighbour_widths_ignored(void)
{
    link_at(2437);
    put("02:00:00:00:0a:11", 5180, -50, 0, 0);
    put("02:00:00:00:0a:12", 5745, -60, 40, 5755);
    put("02:00:00:00:0b:10", 5180, -40, 40, 5190);
    check_width(80, 1, 0);
}

int main(void)
{
    RUN(test_blocks);
    RUN(test_block_starts);
    RUN(test_blocks_cover_the_table);
    RUN(test_router_width_not_connected);
    RUN(test_router_width_read);
    RUN(test_router_width_unusable);
    RUN(test_router_width_guest_has_the_width);
    RUN(test_router_width_strongest_radio);
    RUN(test_router_width_radar);
    RUN(test_router_width_link_on_radar_unseen);
    RUN(test_router_width_link_on_36_unseen);
    RUN(test_router_width_radar_main_without_block);
    RUN(test_router_width_radar_uses_the_read_width);
    RUN(test_router_width_not_connected_on_radar);
    RUN(test_router_width_radio_beats_link);
    RUN(test_router_width_ignores_the_links_own_bss);
    RUN(test_router_width_sibling_and_neighbour_widths_ignored);
    RUN(test_rules_by_channel);
    RUN(test_24_only_1_6_11);
    RUN(test_24_without_1_6_11_takes_any);
    RUN(test_5_skips_radar);
    RUN(test_5_only_radar_takes_radar);
    RUN(test_no_channels);
    RUN(test_pick_halves_the_width);
    RUN(test_pick_only_radar);
    RUN(test_pick_20_before_radar);
    RUN(test_wide_is_the_lowest_piece);
    RUN(test_secondary_is_passed_over);
    RUN(test_secondary_with_an_ap_counts);
    RUN(test_secondary_outside_the_candidates);
    RUN(test_secondary_of_an_upper_channel_radio);
    RUN(test_radar_pick_passes_over_a_secondary);
    RUN(test_radar_ranks_before_the_20mhz_score);
    RUN(test_restart_at_the_routers_width);
    RUN(test_radar_ranks_after_equal_blocks);
    RUN(test_radar_wins_when_better);
    RUN(test_radar_rule_follows_the_width);
    RUN(test_no_5ghz_channels);
    RUN(test_24_wide_is_the_score);
    return test_finish();
}
