/**
 * @file channel_table.h
 * @brief The analyzer's 20 MHz channel centres. Pure data, no I/O.
 */

#ifndef WIFI_SPECTRUM_CHANNEL_TABLE_H
#define WIFI_SPECTRUM_CHANNEL_TABLE_H

#include "config.h"

#include <stddef.h>
#include <stdint.h>

extern const channel_info_t channel_table_24[];   /**< MAX_CHANNELS_2_4GHZ rows */
extern const size_t         channel_table_24_count;
extern const channel_info_t channel_table_5[];    /**< MAX_CHANNELS_5GHZ rows */
extern const size_t         channel_table_5_count;

/** @return The row whose center frequency is @p freq_mhz, or NULL. */
const channel_info_t *channel_table_find(uint16_t freq_mhz);

/** @return 1 for a DFS channel (52 to 144), else 0. */
int channel_table_is_dfs(uint8_t channel);

#define CHANNEL_BLOCK_MAX 8

/**
 * The 5 GHz channels of @p channel's block at @p width_mhz (20, 40, 80 or 160), lowest first.
 * @return How many, or 0 when the channel isn't a 5 GHz table row, the width is another one or
 *         the channel has no block at that width.
 */
size_t channel_table_block(uint8_t channel, uint16_t width_mhz, uint8_t out[CHANNEL_BLOCK_MAX]);

#endif /* WIFI_SPECTRUM_CHANNEL_TABLE_H */
