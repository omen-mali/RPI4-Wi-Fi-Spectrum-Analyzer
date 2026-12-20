/**
 * @file scan_parse.h
 * @brief Parse wpa_supplicant's SCAN_RESULTS, STATUS and SIGNAL_POLL replies,
 *        map frequency to channel, and match APs to the connected router.
 *
 * No I/O except log warnings.
 */

#ifndef WIFI_SPECTRUM_SCAN_PARSE_H
#define WIFI_SPECTRUM_SCAN_PARSE_H

#include "config.h"

#include <stddef.h>
#include <stdint.h>

/**
 * @brief Parse a SCAN_RESULTS reply, at most @p max_results rows.
 *
 * @p response must be NUL-terminated, and @p results must have room for
 * @p max_results entries. @p response is modified, so nothing is allocated.
 * A row is skipped without a bssid, frequency or signal field, or when the
 * frequency isn't 1-65535 or either field doesn't start with a number. A
 * missing SSID gives an empty string.
 *
 * @return Number of entries written to @p results.
 */
size_t scan_parse_results(char *response, scan_result_t *results,
                          size_t max_results);

/** @return The channel whose center is @p freq_mhz, or 0 if it isn't a channel center. */
uint8_t scan_freq_to_channel(uint16_t freq_mhz);

/** @return The band of the channel centered on @p freq_mhz, or BAND_UNKNOWN. */
wifi_band_t scan_freq_to_band(uint16_t freq_mhz);

/** @return Whether @p freq_mhz is 5000 or above, for any frequency, in or off the tables. */
int scan_freq_is_5ghz_side(uint16_t freq_mhz);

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

/** Whether scan_router_flags() has SCAN_SAME_ROUTER. */
int scan_is_same_router(const scan_result_t *e, const link_info_t *link);

/** @return 1 when @p bssid parses into @p out, else 0. */
int scan_parse_bssid(const char *bssid, unsigned char out[6]);

/** @return 1 when two parsed BSSIDs sit in one block, as in scan_same_block(). */
int scan_block_equal(const unsigned char a[6], const unsigned char b[6]);

/** @return 1 when both BSSIDs parse and sit in one block (octets 2 to 5 equal, last octet's high nibble equal), else 0. */
int scan_same_block(const char *bssid_a, const char *bssid_b);

#endif /* WIFI_SPECTRUM_SCAN_PARSE_H */
