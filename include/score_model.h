/**
 * @file score_model.h
 * @brief Channel score model 2: edge loss, a radio's weight and group, the score curve.
 *
 * Pure: no I/O, no allocation. The rules are the score design's "The model".
 */

#ifndef WIFI_SPECTRUM_SCORE_MODEL_H
#define WIFI_SPECTRUM_SCORE_MODEL_H

#include "config.h"

#include <stddef.h>
#include <stdint.h>

#define SCORE_MODEL            2  /* -j start's score_model */
#define SCORE_WEIGHT_FLOOR_DBM (-90)
#define SCORE_SPAN             30 /* weight full (-60 dBm) minus the floor */
#define SCORE_ADJACENT_LOSS_DB 35
#define SCORE_OVERLAP_NUM      3
#define SCORE_OVERLAP_DEN      2
#define SCORE_HALF_LOAD_NUM    7
#define SCORE_HALF_LOAD_DEN    5
#define SCORE_OVERLAP_FACTOR   ((double)SCORE_OVERLAP_NUM / SCORE_OVERLAP_DEN)
#define SCORE_HALF_LOAD        ((double)SCORE_HALF_LOAD_NUM / SCORE_HALF_LOAD_DEN)
#define SCORE_PENALTY_DFS_TENTHS      50
#define SCORE_PENALTY_NOT_1_6_11_TENTHS 150
#define SCORE_PENALTY_DFS      ((float)SCORE_PENALTY_DFS_TENTHS / 10.0f)
#define SCORE_PENALTY_NOT_1_6_11 ((float)SCORE_PENALTY_NOT_1_6_11_TENTHS / 10.0f)

typedef enum {
    SCORE_NONE = 0,
    SCORE_SAME,
    SCORE_COVER,
    SCORE_OVERLAP
} score_group_t;

/** One radio. A @c width_mhz of 0 or 20 is a 20 MHz radio centred on @c freq_mhz. */
typedef struct {
    uint16_t freq_mhz;
    uint16_t width_mhz;
    uint16_t center_mhz;
    int8_t   level_dbm;
} score_radio_t;

/**
 * @brief Loss of a transmitter of @p width_mhz at a channel @p off_mhz from its centre.
 *
 * @p off_mhz is rounded to the nearest 5 MHz. A width other than 40, 80 or 160 counts as 20.
 * @return dB, or -1 when the transmitter doesn't reach the channel.
 */
int score_edge_loss(uint16_t width_mhz, uint16_t off_mhz);

/** @return The loss of a wide transmitter against the radio's level: 3, 6 or 9 dB, else 0. */
int score_width_loss(uint16_t width_mhz);

/**
 * @brief The group of radio @p r on the channel centred at @p cand_freq_mhz, and its weight.
 *
 * A radio whose width is not 40, 80 or 160 is a 20 MHz radio on its main channel.
 *
 * @param[out] weight Numerator over SCORE_SPAN, 0 to SCORE_SPAN.
 * @return SCORE_NONE with weight 0 when the weight is 0, the bands differ or
 *         there is no reach.
 */
score_group_t score_radio_on_channel(const score_radio_t *r, uint16_t cand_freq_mhz,
                                     uint8_t *weight);

/**
 * @brief The score from a channel's integer load numerators over SCORE_SPAN.
 *
 * @return max(0, 100 / (1 + load / SCORE_HALF_LOAD) - penalty), with
 *         load = (2 * (same + cover) + 3 * overlap) / (2 * SCORE_SPAN).
 */
float score_from_loads(uint32_t same, uint32_t cover, uint32_t overlap, float penalty);

/** @return The penalty for @p reason in tenths: 0 for PENALTY_NONE and outside the enum. */
int32_t score_penalty_tenths(penalty_reason_t reason);

/**
 * @brief score_from_loads() in whole tenths, rounded half up, from integers only.
 *
 * A float score can miss a half-way value (1.05 is 1.0499999f), so rank and print this.
 * @return At least 0.
 */
int32_t score_tenths_from_loads(uint32_t same, uint32_t cover, uint32_t overlap,
                                int32_t penalty_tenths);

/**
 * @brief One radio per frequency and BSSID block.
 *
 * Entries that are the connected router's or on an unknown frequency are left out, and an
 * unparseable BSSID is a radio of its own. The level is the strongest entry's. The width and
 * centre come from the strongest entry whose width is not 0, then the wider, then the lower
 * centre. They are 0 when no entry has a width.
 *
 * @param[out] out Room for @p max radios.
 * @return The radios written, at most @p max.
 */
size_t score_group_radios(const scan_buffer_t *scan, score_radio_t *out, size_t max);

#endif /* WIFI_SPECTRUM_SCORE_MODEL_H */
