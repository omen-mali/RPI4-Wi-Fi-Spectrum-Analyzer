/**
 * @file regdomain.h
 * @brief Which 20 MHz channels an AP may legally use in a country.
 *
 * Only a few countries are built in, and unknown codes get the conservative
 * world domain "00". To add one, add a range table and an entry in regdomains[]
 * in regdomain.c.
 *
 * This only filters recommendations. What the radio scans and transmits on
 * comes from wpa_supplicant's "country=" setting.
 */

#ifndef WIFI_SPECTRUM_REGDOMAIN_H
#define WIFI_SPECTRUM_REGDOMAIN_H

#include "config.h"

typedef struct regdomain regdomain_t;

/**
 * @brief Look up a regulatory domain by ISO 3166-1 alpha-2 code.
 *
 * Case-insensitive. Unknown codes return the world domain "00".
 *
 * @param[out] exact  Optional: 1 if the code is built in, 0 for the fallback.
 * @return Never NULL.
 */
const regdomain_t *regdomain_lookup(const char *country, int *exact);

/** @return The domain's code, e.g. "CA" or "00". */
const char *regdomain_code(const regdomain_t *rd);

/** @return 1 if the domain permits the 20 MHz channel, 0 otherwise. */
int regdomain_channel_allowed(const regdomain_t *rd, wifi_band_t band,
                              uint8_t channel);

/** @return 1 for two ASCII letters or "00", 0 otherwise. */
int regdomain_code_is_valid(const char *country);

#endif /* WIFI_SPECTRUM_REGDOMAIN_H */
