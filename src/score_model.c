#include "score_model.h"

#include "scan_parse.h"

#include <limits.h>

#define STEP_MHZ    5
#define CHANNEL_MHZ 20
#define HALF        2
#define WIDTH_40    40
#define WIDTH_80    80
#define WIDTH_160   160
#define LOSS_40_DB  3
#define LOSS_80_DB  6
#define LOSS_160_DB 9
#define EDGE_STEPS  3
#define SCORE_MAX   100.0
#define NO_REACH    INT_MIN /* below any floor */

/* Loss at 5, 10 and 15 MHz beyond the inside of the transmitter's width. */
static const int edge_loss_db[EDGE_STEPS] = {1, 3, 7};

static unsigned abs_diff(unsigned a, unsigned b)
{
    return a > b ? a - b : b - a;
}

static int norm_width(uint16_t width_mhz)
{
    return width_mhz == WIDTH_40 || width_mhz == WIDTH_80 || width_mhz == WIDTH_160
               ? width_mhz
               : CHANNEL_MHZ;
}

int score_edge_loss(uint16_t width_mhz, uint16_t off_mhz)
{
    const int off = ((int)off_mhz + STEP_MHZ / HALF) / STEP_MHZ * STEP_MHZ;
    const int inside = norm_width(width_mhz) / HALF - CHANNEL_MHZ / HALF;
    const int adjacent = inside + CHANNEL_MHZ;

    if (off <= inside) {
        return 0;
    }
    if (off < adjacent) {
        return edge_loss_db[(off - inside) / STEP_MHZ - 1];
    }
    return off == adjacent ? SCORE_ADJACENT_LOSS_DB : -1;
}

int score_width_loss(uint16_t width_mhz)
{
    switch (norm_width(width_mhz)) {
    case WIDTH_40:
        return LOSS_40_DB;
    case WIDTH_80:
        return LOSS_80_DB;
    case WIDTH_160:
        return LOSS_160_DB;
    default:
        return 0;
    }
}

/** Level on the channel from one transmitter, or NO_REACH. */
static int level_on(int level_dbm, uint16_t width_mhz, uint16_t center_mhz, uint16_t cand_mhz)
{
    const int loss = score_edge_loss(width_mhz, (uint16_t)abs_diff(cand_mhz, center_mhz));

    return loss < 0 ? NO_REACH : level_dbm - loss;
}

/** Whether a wide radio decodes the candidate's frames: inside its width, aligned with it. */
static int is_cover(const score_radio_t *r, int width_mhz, uint16_t cand_mhz)
{
    if (scan_freq_is_5ghz_side(cand_mhz)) {
        return abs_diff(cand_mhz, r->center_mhz) <= (unsigned)(width_mhz / HALF - CHANNEL_MHZ / HALF);
    }
    /* A 40 MHz radio on 2.4 GHz: its secondary channel only. */
    return width_mhz == WIDTH_40 && 2 * (int)r->center_mhz - (int)r->freq_mhz == (int)cand_mhz;
}

score_group_t score_radio_on_channel(const score_radio_t *r, uint16_t cand_freq_mhz,
                                     uint8_t *weight)
{
    const int width = norm_width(r->width_mhz);
    const int wide = width > CHANNEL_MHZ;
    int eff;

    *weight = 0;
    if (scan_freq_is_5ghz_side(cand_freq_mhz) != scan_freq_is_5ghz_side(r->freq_mhz)) {
        return SCORE_NONE;
    }
    eff = level_on(r->level_dbm, CHANNEL_MHZ, r->freq_mhz, cand_freq_mhz);
    if (wide) {
        const int w = level_on(r->level_dbm - score_width_loss(r->width_mhz), (uint16_t)width,
                               r->center_mhz, cand_freq_mhz);
        eff = w > eff ? w : eff;
    }
    if (eff <= SCORE_WEIGHT_FLOOR_DBM) {
        return SCORE_NONE;
    }
    eff -= SCORE_WEIGHT_FLOOR_DBM;
    *weight = (uint8_t)(eff > SCORE_SPAN ? SCORE_SPAN : eff);

    if (cand_freq_mhz == r->freq_mhz) {
        return SCORE_SAME;
    }
    return wide && is_cover(r, width, cand_freq_mhz) ? SCORE_COVER : SCORE_OVERLAP;
}

float score_from_loads(uint32_t same, uint32_t cover, uint32_t overlap, float penalty)
{
    const double load = (SCORE_OVERLAP_DEN * ((double)same + (double)cover) +
                         SCORE_OVERLAP_NUM * (double)overlap) /
                        (SCORE_OVERLAP_DEN * (double)SCORE_SPAN);
    const double score = SCORE_MAX / (1.0 + load / SCORE_HALF_LOAD) - (double)penalty;

    return score > 0.0 ? (float)score : 0.0f;
}
