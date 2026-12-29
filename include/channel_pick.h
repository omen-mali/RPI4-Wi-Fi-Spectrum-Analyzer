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

typedef struct {
    uint16_t width_mhz;  /* 20, 40, 80 or 160 */
    uint8_t  assumed;    /* not read from the router's radio */
    uint8_t  radar_ok;   /* the router's 5 GHz radio is on a radar channel now */
} pick_width_t;

/**
 * The connected router's 5 GHz width: the radio's when it is 20, 40, 80 or 160, else 80
 * assumed. @c radar_ok when the radio's main channel or any channel of its block is radar.
 * With no radio in the scan, a connected link on a 5 GHz channel decides @c radar_ok alone.
 */
pick_width_t pick_router_width(const scan_buffer_t *scan);

#endif /* WIFI_SPECTRUM_CHANNEL_PICK_H */
