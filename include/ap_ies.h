/**
 * @file ap_ies.h
 * @brief Channel width, centre and load from an AP's information elements.
 *
 * Pure: no I/O, no allocation, and the hex is never logged.
 */

#ifndef WIFI_SPECTRUM_AP_IES_H
#define WIFI_SPECTRUM_AP_IES_H

#include "config.h"

#include <stddef.h>
#include <stdint.h>

/**
 * @brief Parse the hex text of an element list into @p out.
 *
 * Walks the elements in place. The width and centre are 20 MHz on the primary
 * with no HT Operation element, and a short VHT element is ignored. They are
 * unknown (0) for a short HT element, an HT primary channel that isn't
 * @p primary_freq's, or a width that isn't on a real channel containing it.
 * The load comes from BSS Load. Each value is set or unknown on its own.
 *
 * @return 0 for a well-formed, non-empty list. -1 with @p out zeroed for an
 *         empty list, odd length, a non-hex digit or a cut element.
 */
int ap_ies_parse(const char *hex, size_t hex_len, uint16_t primary_freq,
                 ap_ies_t *out);

/**
 * @brief Parse a `BSS <bssid> MASK=0x402` reply ("bssid=" and "ie=" lines).
 *
 * @p reply must be NUL-terminated and is modified.
 *
 * @return As ap_ies_parse(), and -1 with @p out zeroed when the reply's BSSID
 *         isn't @p bssid (any case) or its "ie=" line is missing or empty.
 */
int ap_ies_from_bss_reply(char *reply, const char *bssid, uint16_t primary_freq,
                          ap_ies_t *out);

#endif /* WIFI_SPECTRUM_AP_IES_H */
