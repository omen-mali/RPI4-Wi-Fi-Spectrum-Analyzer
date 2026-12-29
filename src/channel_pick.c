#include "channel_pick.h"
#include "channel_table.h"
#include "score_model.h"

static pick_rule_t rule_of(const channel_metric_t *m)
{
    const uint8_t ch = m->channel_number;

    if (m->band == BAND_2_4_GHZ && ch != 1 && ch != 6 && ch != 11) {
        return PICK_RULE_NOT_1_6_11;
    }
    if (m->band == BAND_5_GHZ && channel_table_is_dfs(ch)) {
        return PICK_RULE_RADAR;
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

void channel_pick(analysis_result_t *r)
{
    for (size_t i = 0; i < r->channel_count; i++) {
        r->channels[i].pick_rule = (uint8_t)rule_of(&r->channels[i]);
    }
    pick_band(r, BAND_2_4_GHZ, &r->best_channel_2_4ghz, &r->best_tenths_2_4ghz);
    pick_band(r, BAND_5_GHZ, &r->best_channel_5ghz, &r->best_tenths_5ghz);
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
