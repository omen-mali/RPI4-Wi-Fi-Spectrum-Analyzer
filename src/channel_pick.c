#include "channel_pick.h"
#include "channel_table.h"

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
