/**
 * @file channel_pick.h
 * @brief Pick rules and each band's recommended channel.
 *
 * Pure: no I/O, no allocation.
 */

#ifndef WIFI_SPECTRUM_CHANNEL_PICK_H
#define WIFI_SPECTRUM_CHANNEL_PICK_H

#include "config.h"
#include "score_model.h"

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

/**
 * @brief Sets every channel's pick_rule and wide_tenths, each band's best channel and tenths,
 *        and the 5 GHz width and radar pick.
 *
 * 2.4 GHz: the highest score_tenths among the channels without a rule, the lowest channel on a
 * tie, and among all its channels when each has a rule.
 * 
 * 5 GHz: the best-ranked channel whose block at the used width is all in @p r, radar held back
 * unless @p w->radar_ok. The used width starts at @p w's and halves while nothing is left, then
 * starts again with radar allowed. @p radios are the scan's grouped radios, which mark a wide
 * neighbour's secondary.
 * 
 * Best channel 0: the band has none. @p w->width_mhz must be 20, 40, 80 or 160, as from
 * pick_router_width(). @p r->channels must be scored, in ascending order per band, and hold
 * only the channels the country allows.
 */
void channel_pick(analysis_result_t *r, const pick_width_t *w,
                  const score_radio_t *radios, size_t radio_count);

#endif /* WIFI_SPECTRUM_CHANNEL_PICK_H */
