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
#define SCORE_MAX_TENTHS 1000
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

/*
 * With half load H = NUM / DEN and load L / D, D = SCORE_OVERLAP_DEN * SCORE_SPAN:
 * 100 / (1 + L / (D * H)) = 100 * NUM * D / (NUM * D + DEN * L).
 */
int32_t score_tenths_from_loads(uint32_t same, uint32_t cover, uint32_t overlap)
{
    const int64_t d   = (int64_t)SCORE_OVERLAP_DEN * SCORE_SPAN;
    const int64_t l   = SCORE_OVERLAP_DEN * ((int64_t)same + (int64_t)cover) +
                        SCORE_OVERLAP_NUM * (int64_t)overlap;
    const int64_t num = (int64_t)SCORE_MAX_TENTHS * SCORE_HALF_LOAD_NUM * d;
    const int64_t den = SCORE_HALF_LOAD_NUM * d + SCORE_HALF_LOAD_DEN * l;

    return (int32_t)((HALF * num + den) / (HALF * den));
}

typedef struct {
    unsigned char mac[6];
    uint8_t       parsed;
    uint8_t       counted;
} entry_info_t;

static int same_radio(const scan_buffer_t *scan, const entry_info_t *info, size_t a, size_t b)
{
    return scan->entries[a].freq_mhz == scan->entries[b].freq_mhz && info[a].parsed &&
           info[b].parsed && scan_block_equal(info[a].mac, info[b].mac);
}

static int better_width(const scan_result_t *a, const scan_result_t *b)
{
    if (a->signal_dbm != b->signal_dbm) {
        return a->signal_dbm > b->signal_dbm;
    }
    if (a->ies.width_mhz != b->ies.width_mhz) {
        return a->ies.width_mhz > b->ies.width_mhz;
    }
    return a->ies.center_mhz < b->ies.center_mhz;
}

/* @p first must be the radio's earliest counted entry. */
static score_radio_t radio_of(const scan_buffer_t *scan, const entry_info_t *info, size_t n,
                              size_t first)
{
    const scan_result_t *lead  = &scan->entries[first];
    const scan_result_t *width = lead->ies.width_mhz ? lead : NULL;
    int8_t               level = lead->signal_dbm;

    for (size_t j = first + 1; j < n; j++) {
        const scan_result_t *e = &scan->entries[j];

        if (!info[j].counted || !same_radio(scan, info, first, j)) {
            continue;
        }
        if (e->signal_dbm > level) {
            level = e->signal_dbm;
        }
        if (e->ies.width_mhz && (!width || better_width(e, width))) {
            width = e;
        }
    }
    return (score_radio_t){
        .freq_mhz   = lead->freq_mhz,
        .width_mhz  = width ? width->ies.width_mhz : 0,
        .center_mhz = width ? width->ies.center_mhz : 0,
        .level_dbm  = level,
    };
}

size_t score_group_radios(const scan_buffer_t *scan, score_radio_t *out, size_t max)
{
    entry_info_t info[MAX_SCAN_RESULTS];
    const size_t n = scan->count < MAX_SCAN_RESULTS ? scan->count : MAX_SCAN_RESULTS;
    size_t       radios = 0;

    for (size_t i = 0; i < n; i++) {
        const scan_result_t *e = &scan->entries[i];

        info[i].parsed  = (uint8_t)scan_parse_bssid(e->bssid, info[i].mac);
        info[i].counted = e->band != BAND_UNKNOWN && !scan_is_same_router(e, &scan->link);
    }
    for (size_t i = 0; i < n && radios < max; i++) {
        int first = info[i].counted;

        for (size_t j = 0; first && j < i; j++) {
            first = !info[j].counted || !same_radio(scan, info, j, i);
        }
        if (first) {
            out[radios++] = radio_of(scan, info, n, i);
        }
    }
    return radios;
}

int score_router_radio_5ghz(const scan_buffer_t *scan, score_radio_t *out)
{
    const size_t n = scan->count < MAX_SCAN_RESULTS ? scan->count : MAX_SCAN_RESULTS;
    const scan_result_t *lead = NULL;

    for (size_t i = 0; i < n; i++) {
        const scan_result_t *e = &scan->entries[i];

        if (e->band == BAND_5_GHZ && scan_is_same_router(e, &scan->link) &&
            (!lead || e->signal_dbm > lead->signal_dbm ||
             (e->signal_dbm == lead->signal_dbm && e->freq_mhz < lead->freq_mhz))) {
            lead = e;
        }
    }
    if (!lead) {
        return 0;
    }

    const scan_result_t *width = NULL;

    for (size_t i = 0; i < n; i++) {
        const scan_result_t *e = &scan->entries[i];

        if (e->freq_mhz != lead->freq_mhz || !scan_is_same_router(e, &scan->link)) {
            continue;
        }
        if (e->ies.width_mhz && (!width || better_width(e, width))) {
            width = e;
        }
    }
    out->freq_mhz   = lead->freq_mhz;
    out->width_mhz  = width ? width->ies.width_mhz : 0;
    out->center_mhz = width ? width->ies.center_mhz : 0;
    out->level_dbm  = lead->signal_dbm;
    return 1;
}
