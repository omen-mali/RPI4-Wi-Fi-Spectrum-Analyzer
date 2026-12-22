/**
 * @file width_cache.h
 * @brief The last width and centre read for each AP, for scans that couldn't read them.
 *
 * Pure: no I/O, no allocation.
 */

#ifndef WIFI_SPECTRUM_WIDTH_CACHE_H
#define WIFI_SPECTRUM_WIDTH_CACHE_H

#include "config.h"

#include <stddef.h>
#include <stdint.h>

/** Scans with results that a reading is reused for after the one that read it. */
#define WIDTH_CACHE_SCANS 6

/** One AP's reading. A zero width marks a free slot. */
typedef struct {
    char     bssid[BSSID_STR_LEN];
    uint16_t freq_mhz;
    uint16_t width_mhz;
    uint16_t center_mhz;
    uint8_t  age;               /**< Calls since the read, the reading one included */
} width_reading_t;

/** Zero it before the first scan. Only width_cache_apply() touches the readings. */
typedef struct {
    width_reading_t readings[MAX_SCAN_RESULTS];
} width_cache_t;

/**
 * @brief Store this scan's readings and fill the entries that have none.
 *
 * Call once per scan with results. An entry with @p read[i] 1 replaces the
 * reading for its BSSID and frequency. Every other entry takes the width and
 * centre of that reading, if one is at most WIDTH_CACHE_SCANS scans old, and
 * keeps its own load. A full table replaces its oldest reading that isn't for
 * one of @p entries, and drops the new reading if every one is.
 *
 * @param read   @p count flags: 1 where the entry's nonzero width was read in
 *               this scan.
 * @param count  At most MAX_SCAN_RESULTS. Entries past it are left alone.
 */
void width_cache_apply(width_cache_t *c, scan_result_t *entries, const uint8_t *read,
                       size_t count);

#endif /* WIFI_SPECTRUM_WIDTH_CACHE_H */
