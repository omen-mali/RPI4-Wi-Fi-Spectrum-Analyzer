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

#endif /* WIFI_SPECTRUM_CHANNEL_TABLE_H */
