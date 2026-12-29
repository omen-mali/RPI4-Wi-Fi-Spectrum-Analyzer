#include "channel_pick.h"
#include "test.h"

#include <string.h>

static analysis_result_t r;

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
    channel_pick(&r);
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
    channel_pick(&r);
    CHECK_EQ_INT(r.best_channel_2_4ghz, 1);
    CHECK_EQ_INT(r.best_tenths_2_4ghz, 894);
}

static void test_24_without_1_6_11_takes_any(void)
{
    reset();
    add(2, 900);
    add(3, 950);
    add(4, 950);
    channel_pick(&r);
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
    channel_pick(&r);
    CHECK_EQ_INT(r.best_channel_5ghz, 36);
    CHECK_EQ_INT(r.best_tenths_5ghz, 583);
}

static void test_5_only_radar_takes_radar(void)
{
    reset();
    add(52, 900);
    add(56, 950);
    channel_pick(&r);
    CHECK_EQ_INT(r.best_channel_5ghz, 56);
    CHECK_EQ_INT(r.best_tenths_5ghz, 950);
    CHECK_EQ_INT(r.channels[1].pick_rule, PICK_RULE_RADAR);
}

static void test_no_channels(void)
{
    reset();
    r.best_channel_2_4ghz = 6;
    r.best_channel_5ghz   = 36;
    channel_pick(&r);
    CHECK_EQ_INT(r.best_channel_2_4ghz, 0);
    CHECK_EQ_INT(r.best_channel_5ghz, 0);
}

int main(void)
{
    RUN(test_rules_by_channel);
    RUN(test_24_only_1_6_11);
    RUN(test_24_without_1_6_11_takes_any);
    RUN(test_5_skips_radar);
    RUN(test_5_only_radar_takes_radar);
    RUN(test_no_channels);
    return test_finish();
}
