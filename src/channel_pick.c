#include "channel_pick.h"
#include "channel_table.h"
#include "score_model.h"

typedef enum { RADAR_HELD, RADAR_ALLOWED, RADAR_ONLY } radar_filter_t;

static pick_rule_t rule_24ghz(const channel_metric_t *m)
{
    const uint8_t ch = m->channel_number;

    if (m->band == BAND_2_4_GHZ && ch != 1 && ch != 6 && ch != 11) {
        return PICK_RULE_NOT_1_6_11;
    }
    return PICK_RULE_NONE;
}

/** The first highest score in @p band among the channels without a rule, else among all. */
static void pick_band(const analysis_result_t *r, wifi_band_t band, uint8_t *channel,
                      int32_t *tenths)
{
    *channel = 0;
    *tenths  = 0;
    for (int any = 0; any <= 1 && *channel == 0; any++) {
        for (size_t i = 0; i < r->channel_count; i++) {
            const channel_metric_t *m = &r->channels[i];

            if (m->band == band && (any || m->pick_rule == PICK_RULE_NONE) &&
                (*channel == 0 || m->score_tenths > *tenths)) {
                *channel = m->channel_number;
                *tenths  = m->score_tenths;
            }
        }
    }
}

/** @return The index of 5 GHz channel @p ch in @p r, or r->channel_count. */
static size_t index_5ghz(const analysis_result_t *r, uint8_t ch)
{
    size_t i = 0;

    while (i < r->channel_count &&
           (r->channels[i].band != BAND_5_GHZ || r->channels[i].channel_number != ch)) {
        i++;
    }
    return i;
}

static int32_t wide_score(const analysis_result_t *r, const uint8_t *block, size_t n)
{
    int32_t low = WIDE_NONE;

    for (size_t k = 0; k < n && k < CHANNEL_BLOCK_MAX; k++) {
        const size_t i = index_5ghz(r, block[k]);

        if (i >= r->channel_count) {
            return WIDE_NONE;
        }
        if (k == 0 || r->channels[i].score_tenths < low) {
            low = r->channels[i].score_tenths;
        }
    }
    return low;
}

static int holds_radar(const uint8_t *block, size_t n)
{
    for (size_t k = 0; k < n && k < CHANNEL_BLOCK_MAX; k++) {
        if (channel_table_is_dfs(block[k])) {
            return 1;
        }
    }
    return 0;
}

static void apply_width(analysis_result_t *r, uint16_t width_mhz)
{
    for (size_t i = 0; i < r->channel_count; i++) {
        channel_metric_t *m = &r->channels[i];
        uint8_t           block[CHANNEL_BLOCK_MAX];
        size_t            n;

        if (m->band != BAND_5_GHZ) {
            continue;
        }
        n = channel_table_block(m->channel_number, width_mhz, block);
        m->wide_tenths = wide_score(r, block, n);
        m->pick_rule   = (uint8_t)(channel_table_is_dfs(m->channel_number) || holds_radar(block, n)
                                       ? PICK_RULE_RADAR : PICK_RULE_NONE);
    }
}

/** The other channel of a 40, 80 or 160 MHz 5 GHz radio's 40 MHz block, else 0. */
static uint8_t radio_secondary(const score_radio_t *radio)
{
    const channel_info_t *row = channel_table_find(radio->freq_mhz);
    uint8_t               block[CHANNEL_BLOCK_MAX];

    if (!row || row->band != BAND_5_GHZ ||
        (radio->width_mhz != 40 && radio->width_mhz != 80 && radio->width_mhz != 160) ||
        channel_table_block(row->channel_number, 40, block) != 2) {
        return 0;
    }
    return block[0] == row->channel_number ? block[1] : block[0];
}

/** A channel with an AP of its own is never a secondary, whatever overlaps it. */
static int is_neighbours_secondary(const channel_metric_t *m, const score_radio_t *radios,
                                   size_t radio_count)
{
    if (m->band != BAND_5_GHZ || m->ap_count != 0) {
        return 0;
    }
    for (size_t i = 0; i < radio_count; i++) {
        if (radio_secondary(&radios[i]) == m->channel_number) {
            return 1;
        }
    }
    return 0;
}

static int ranks_before(const channel_metric_t *a, uint8_t a_secondary,
                        const channel_metric_t *b, uint8_t b_secondary)
{
    const int a_radar = a->pick_rule == PICK_RULE_RADAR;
    const int b_radar = b->pick_rule == PICK_RULE_RADAR;

    if (a->wide_tenths != b->wide_tenths) {
        return a->wide_tenths > b->wide_tenths;
    }
    if (a_radar != b_radar) {
        return !a_radar;
    }
    if (a_secondary != b_secondary) {
        return !a_secondary;
    }
    if (a->score_tenths != b->score_tenths) {
        return a->score_tenths > b->score_tenths;
    }
    return a->channel_number < b->channel_number;
}

/** @return The best-ranked candidate @p filter lets through, or r->channel_count. */
static size_t best_5ghz(const analysis_result_t *r, const uint8_t *secondary,
                        radar_filter_t filter)
{
    size_t best = r->channel_count;

    for (size_t i = 0; i < r->channel_count; i++) {
        const channel_metric_t *m = &r->channels[i];
        const int               radar = m->pick_rule == PICK_RULE_RADAR;

        if (m->band != BAND_5_GHZ || m->wide_tenths == WIDE_NONE ||
            (filter == RADAR_HELD && radar) || (filter == RADAR_ONLY && !radar)) {
            continue;
        }
        if (best == r->channel_count ||
            ranks_before(m, secondary[i], &r->channels[best], secondary[best])) {
            best = i;
        }
    }
    return best;
}

/**
 * Leaves @p r at the used width.
 * @return The pick's index, or r->channel_count when no width has a candidate.
 */
static size_t search_width(analysis_result_t *r, const pick_width_t *w, const uint8_t *secondary)
{
    for (uint8_t radar = (uint8_t)(w->radar_ok != 0); radar <= 1; radar++) {
        for (uint16_t width = w->width_mhz; width >= 20; width = (uint16_t)(width / 2)) {
            size_t pick;

            apply_width(r, width);
            pick = best_5ghz(r, secondary, radar ? RADAR_ALLOWED : RADAR_HELD);
            if (pick < r->channel_count) {
                r->width_5ghz = width;
                r->radar_5ghz = radar;
                return pick;
            }
        }
    }
    return r->channel_count;
}

static void pick_5ghz(analysis_result_t *r, const pick_width_t *w, const uint8_t *secondary)
{
    size_t pick, radar;

    r->best_channel_5ghz  = 0;
    r->best_tenths_5ghz   = 0;
    r->radar_channel_5ghz = 0;
    r->radar_tenths_5ghz  = 0;
    r->width_5ghz         = w->width_mhz;
    r->width_5ghz_assumed = w->assumed;
    r->radar_5ghz         = w->radar_ok;

    pick = search_width(r, w, secondary);
    if (pick >= r->channel_count) {
        return;
    }
    r->best_channel_5ghz = r->channels[pick].channel_number;
    r->best_tenths_5ghz  = r->channels[pick].wide_tenths;

    radar = best_5ghz(r, secondary, RADAR_ONLY);
    if (radar < r->channel_count) {
        r->radar_channel_5ghz = r->channels[radar].channel_number;
        r->radar_tenths_5ghz  = r->channels[radar].wide_tenths;
    }
}

void channel_pick(analysis_result_t *r, const pick_width_t *w,
                  const score_radio_t *radios, size_t radio_count)
{
    uint8_t secondary[MAX_CHANNELS_TOTAL] = { 0 };

    for (size_t i = 0; i < r->channel_count && i < MAX_CHANNELS_TOTAL; i++) {
        channel_metric_t *m = &r->channels[i];

        m->pick_rule   = (uint8_t)rule_24ghz(m);
        m->wide_tenths = m->band == BAND_5_GHZ ? WIDE_NONE : m->score_tenths;
        secondary[i]   = (uint8_t)is_neighbours_secondary(m, radios, radio_count);
    }
    pick_band(r, BAND_2_4_GHZ, &r->best_channel_2_4ghz, &r->best_tenths_2_4ghz);
    pick_5ghz(r, w, secondary);
}

static int valid_width(uint16_t w)
{
    return w == 20 || w == 40 || w == 80 || w == 160;
}

static int row_is_dfs(uint16_t freq_mhz)
{
    const channel_info_t *row = channel_table_find(freq_mhz);

    return row && row->band == BAND_5_GHZ && channel_table_is_dfs(row->channel_number);
}

pick_width_t pick_router_width(const scan_buffer_t *scan)
{
    pick_width_t  w = { .width_mhz = 80, .assumed = 1, .radar_ok = 0 };
    score_radio_t radio;

    if (!score_router_radio_5ghz(scan, &radio)) {
        w.radar_ok = scan->link.connected && row_is_dfs(scan->link.freq_mhz);
        return w;
    }
    if (valid_width(radio.width_mhz)) {
        w.width_mhz = radio.width_mhz;
        w.assumed   = 0;
    }

    const channel_info_t *row = channel_table_find(radio.freq_mhz);
    uint8_t               block[CHANNEL_BLOCK_MAX];
    size_t                count = 0;

    if (row && row->band == BAND_5_GHZ) {
        w.radar_ok = (uint8_t)channel_table_is_dfs(row->channel_number);
        count = channel_table_block(row->channel_number, w.assumed ? 20 : w.width_mhz, block);
    }
    for (size_t i = 0; i < count; i++) {
        w.radar_ok |= (uint8_t)channel_table_is_dfs(block[i]);
    }
    return w;
}
