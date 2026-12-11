/**
 * @file scan_parse.h
 * @brief Parse wpa_supplicant's SCAN_RESULTS, STATUS and SIGNAL_POLL replies,
 *        map frequency to channel, and match APs to the connected router.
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

/** How a scan entry relates to the connected AP (scan_router_flags()). */
enum {
    SCAN_OWN         = 1u << 0, /**< the connected BSSID itself (any case) */
    SCAN_SAME_RADIO  = 1u << 1, /**< SCAN_OWN, or a sibling on its radio */
    SCAN_SAME_ROUTER = 1u << 2, /**< SCAN_SAME_RADIO, or the other band's radio */
};

/**
 * @brief Classify @p e against the connected AP in @p link.
 *
 * A sibling has a BSSID that may differ in its first octet and within the
 * last octet's block of 16 (…:50-…:5f), which is how routers number extra
 * networks. On the link's frequency it is on the same radio (a guest
 * network), on the other band it is the router's other radio. A heuristic:
 * a same-vendor AP in the same block matches too, and a same-block BSSID on
 * another channel of the same band does not match, so a tri-band router's
 * second 5 GHz radio counts as a neighbour. Siblings need the link's
 * frequency. Malformed BSSIDs never match.
 *
 * @return SCAN_* bits, 0 when not connected.
 */
unsigned scan_router_flags(const scan_result_t *e, const link_info_t *link);

int scan_is_connected_bssid(const scan_result_t *e, const link_info_t *link);
int scan_is_same_radio(const scan_result_t *e, const link_info_t *link);
int scan_is_same_router(const scan_result_t *e, const link_info_t *link);

#endif /* WIFI_SPECTRUM_SCAN_PARSE_H */
