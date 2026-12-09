/**
 * @file scan_parse.h
 * @brief Parse wpa_supplicant SCAN_RESULTS replies; map frequency to channel.
 *
 * Pure text processing (it only logs warnings), used by wifi_scanner.c.
 */

#ifndef WIFI_SPECTRUM_SCAN_PARSE_H
#define WIFI_SPECTRUM_SCAN_PARSE_H

#include "config.h"

#include <stddef.h>
#include <stdint.h>

/**
 * @brief Parse a SCAN_RESULTS reply (header line + tab-separated rows).
 *
 * Tokenizes @p response in place (it is modified). Rows missing the bssid,
 * frequency or signal field, or with an unparseable frequency or signal,
 * are skipped. A missing SSID gives an empty string.
 *
 * @param response     Mutable, NUL-terminated SCAN_RESULTS text.
 * @param results      Output array.
 * @param max_results  Capacity of @p results.
 * @return Number of entries written.
 */
size_t scan_parse_results(char *response, scan_result_t *results,
                          size_t max_results);

/** @return The channel for a center frequency in MHz, or 0 if unknown. */
uint8_t scan_freq_to_channel(uint16_t freq_mhz);

/** @return BAND_5_GHZ for 5000 MHz and above, otherwise BAND_2_4_GHZ. */
wifi_band_t scan_freq_to_band(uint16_t freq_mhz);

/**
 * @brief Parse a STATUS reply (key=value lines) in place into @p out.
 *
 * Reads wpa_state, bssid, ssid and freq. @p out is zeroed first, so a FAIL
 * or unknown reply leaves it zeroed.
 */
void scan_parse_status(char *reply, link_info_t *out);

/**
 * @brief Parse a SIGNAL_POLL reply in place into @p out.
 *
 * Sets rssi_dbm and linkspeed_mbps, and has_signal only when RSSI parsed.
 * Other fields are left alone.
 */
void scan_parse_signal_poll(char *reply, link_info_t *out);

/** Whether @p e is the AP @p link is associated with (same BSSID, any case). */
int scan_is_connected_bssid(const scan_result_t *e, const link_info_t *link);

/**
 * @brief Whether @p e is the connected AP or another network on its radio,
 *        such as a guest network.
 *
 * A sibling is on the same frequency, with a BSSID that may differ in its
 * first octet and within the last octet's block of 16 (…:50-…:5f), which is
 * how routers number extra networks on one radio. A heuristic: a separate
 * same-vendor AP in the same block would match too. Malformed BSSIDs never
 * match.
 */
int scan_is_same_radio(const scan_result_t *e, const link_info_t *link);

#endif /* WIFI_SPECTRUM_SCAN_PARSE_H */
