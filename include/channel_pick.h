/**
 * @file channel_pick.h
 * @brief Pick rules and each band's recommended channel.
 *
 * Pure: no I/O, no allocation.
 */

#ifndef WIFI_SPECTRUM_CHANNEL_PICK_H
#define WIFI_SPECTRUM_CHANNEL_PICK_H

#include "config.h"

/**
 * @brief Sets every channel's pick_rule and each band's best channel and tenths.
 *
 * A band's best is the highest score_tenths among its channels without a rule, the lowest
 * channel on a tie, and among all its channels when each has a rule. Best channel 0: the band
 * has none. @p r->channels must be scored and in ascending order per band.
 */
void channel_pick(analysis_result_t *r);

#endif /* WIFI_SPECTRUM_CHANNEL_PICK_H */
