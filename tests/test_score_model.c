/** Tests for score model 2. */

#include "score_model.h"
#include "test.h"

#include <math.h>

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
    CHECK_NEAR(score_from_loads(0, 0, 0, 0), 100, 0.001);
    CHECK_NEAR(score_from_loads(42, 0, 0, 0), 50, 1e-5);
    CHECK_NEAR(score_from_loads(150, 0, 0, 0), 21.875, 1e-5);
    CHECK_NEAR(score_from_loads(0, 0, 30, 0), 48.2759, 0.001);
    CHECK_NEAR(score_from_loads(0, 24, 0, 0), 63.6364, 0.001);
    CHECK_NEAR(score_from_loads(12, 6, 10, 0), 56, 0.001);
    CHECK_NEAR(score_from_loads(42, 0, 0, SCORE_PENALTY_OFF_GRID), 35, 1e-5);
    CHECK_NEAR(score_from_loads(42, 0, 0, SCORE_PENALTY_DFS), 45, 1e-5);
    CHECK_NEAR(score_from_loads(0, 0, 0, 5), 95, 0.001);
    CHECK_NEAR(score_from_loads(300, 0, 0, 15), 0, 0.001);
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
    return test_finish();
}
