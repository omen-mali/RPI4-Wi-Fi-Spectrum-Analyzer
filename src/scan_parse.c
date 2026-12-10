/**
 * @file scan_parse.c
 * @brief SCAN_RESULTS parsing and frequency-to-channel mapping.
 *
 * wpa_supplicant's SCAN_RESULTS reply is a header line followed by one
 * tab-separated row per AP:
 *
 *     bssid / frequency / signal level / flags / ssid
 *     00:11:22:33:44:55\t2412\t-45\t[WPA2-PSK-CCMP][ESS]\tMyNetwork
 *     AA:BB:CC:DD:EE:FF\t5180\t-67\t[WPA2-PSK-CCMP][ESS]\tOtherNet
 *
 *   - bssid:        MAC address of the AP
 *   - frequency:    center frequency in MHz
 *   - signal level: RSSI in dBm (negative)
 *   - flags:        security and capability flags (not used here)
 *   - ssid:         network name, empty for a hidden network
 */

#include "scan_parse.h"
#include "logger.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* =========================================================================
 * Frequency-to-Channel Conversion
 * ========================================================================= */

/**
 * @brief Convert a Wi-Fi center frequency in MHz to a channel number.
 *
 *   2.4 GHz band:
 *     Channel 1-13:  freq = 2407 + (channel * 5)  =>  channel = (freq - 2407) / 5
 *     Channel 14:    freq = 2484  (special case)
 *
 *   5 GHz band:
 *     Channel = (freq - 5000) / 5
 *     Example: 5180 MHz => channel 36,  5745 MHz => channel 149
 *
 * @param freq_mhz  Center frequency in MHz.
 * @return Channel number, or 0 if the frequency is unrecognized.
 */
uint8_t scan_freq_to_channel(uint16_t freq_mhz)
{
    if (freq_mhz == 2484) {
        return 14;
    } else if (freq_mhz >= 2412 && freq_mhz <= 2472) {
        return (uint8_t)((freq_mhz - 2407) / 5);
    } else if (freq_mhz >= 5180 && freq_mhz <= 5825) {
        return (uint8_t)((freq_mhz - 5000) / 5);
    }

    LOG_WRN("Unknown frequency: %u MHz", freq_mhz);
    return 0;
}

/**
 * @brief Determine which band a frequency belongs to.
 *
 * @param freq_mhz  Center frequency in MHz.
 * @return BAND_5_GHZ for 5000 MHz and above, otherwise BAND_2_4_GHZ.
 */
wifi_band_t scan_freq_to_band(uint16_t freq_mhz)
{
    if (freq_mhz >= 5000) {
        return BAND_5_GHZ;
    }
    return BAND_2_4_GHZ;
}

/* =========================================================================
 * SCAN_RESULTS Parsing
 * ========================================================================= */

/**
 * @brief Split off the next delimiter-separated field, in place.
 *
 * Unlike strtok_r(), this keeps empty fields: "a\t\tb" yields "a", "", "b".
 * That matters for SCAN_RESULTS, where hidden networks leave the SSID column
 * empty (the line ends in "\t"). strtok_r() would collapse that and return
 * NULL for the SSID.
 *
 * @param cursor  In/out: start of the remaining text; advanced past the
 *                delimiter, or set to NULL once the last field is returned.
 * @param delim   Field delimiter character.
 * @return The field (NUL-terminated in place), or NULL if no field remains.
 */
static char *next_field(char **cursor, char delim)
{
    char *start = *cursor;
    char *end;

    if (start == NULL) {
        return NULL;
    }

    end = strchr(start, delim);
    if (end) {
        *end = '\0';
        *cursor = end + 1;
    } else {
        *cursor = NULL;
    }
    return start;
}

/**
 * @brief Copy wpa_supplicant's escaped SSID text into @p dst (MAX_SSID_LEN).
 *
 * The text escapes bytes as \xNN and specials as \\, \" and so on, so it can
 * run past 32 characters. When it's cut, a trailing partial escape is
 * dropped, so a reader decoding the escapes never sees half of one.
 */
static void copy_ssid(char *dst, const char *src)
{
    size_t n;

    snprintf(dst, MAX_SSID_LEN, "%s", src);
    n = strlen(dst);
    if (strlen(src) == n) {
        return;
    }
    for (size_t k = 1; k <= 3 && k <= n; k++) {
        size_t i = n - k;
        size_t run = 0;

        if (dst[i] != '\\') {
            continue;
        }
        while (run < i && dst[i - 1 - run] == '\\') {
            run++;
        }
        if (run % 2 != 0) {
            continue;                   /* second half of "\\" */
        }
        if (k < ((i + 1 < n && dst[i + 1] == 'x') ? 4u : 2u)) {
            dst[i] = '\0';
        }
        return;
    }
}

/**
 * @brief Parse the text response from a SCAN_RESULTS command into
 *        structured scan_result_t entries.
 *
 * The response is tokenized IN PLACE (it is modified), so no allocation
 * happens on this real-time path. Lines that are missing the bssid,
 * frequency or signal field, or have an unparseable frequency or signal
 * level, are skipped.
 * An empty or missing SSID (hidden network) gives an empty string.
 *
 * @param response     Mutable SCAN_RESULTS text (header line + rows).
 * @param results      Output array of scan_result_t entries.
 * @param max_results  Maximum number of entries to write.
 * @return Number of entries successfully parsed.
 */
size_t scan_parse_results(char *response,
                          scan_result_t *results,
                          size_t max_results)
{
    char  *cursor = response;
    char  *line;
    size_t count = 0;

    /* Skip the header line ("bssid / frequency / signal level / ..."). */
    (void)next_field(&cursor, '\n');

    while (count < max_results && (line = next_field(&cursor, '\n')) != NULL) {
        char *field_cursor = line;
        char *bssid = next_field(&field_cursor, '\t');
        char *freq  = next_field(&field_cursor, '\t');
        char *level = next_field(&field_cursor, '\t');
        char *flags = next_field(&field_cursor, '\t');
        char *ssid  = next_field(&field_cursor, '\t');
        char *endp;
        unsigned long freq_val;
        long          level_val;
        scan_result_t *r;

        (void)flags;

        if (!bssid || !freq || !level || bssid[0] == '\0') {
            continue;   /* blank or malformed line */
        }

        freq_val = strtoul(freq, &endp, 10);
        if (endp == freq || freq_val == 0 || freq_val > UINT16_MAX) {
            LOG_WRN("Skipping scan row with bad frequency '%s'", freq);
            continue;
        }

        level_val = strtol(level, &endp, 10);
        if (endp == level) {
            LOG_WRN("Skipping scan row with bad signal level '%s'", level);
            continue;
        }
        if (level_val < INT8_MIN) level_val = INT8_MIN;
        if (level_val > INT8_MAX) level_val = INT8_MAX;

        r = &results[count];
        snprintf(r->bssid, sizeof(r->bssid), "%s", bssid);
        copy_ssid(r->ssid, ssid ? ssid : "");
        r->freq_mhz   = (uint16_t)freq_val;
        r->signal_dbm = (int8_t)level_val;
        r->channel    = scan_freq_to_channel(r->freq_mhz);
        r->band       = scan_freq_to_band(r->freq_mhz);

        count++;
    }

    if (count == max_results && cursor != NULL && *cursor != '\0') {
        LOG_WRN("More than %zu scan results; extra entries dropped", max_results);
    }

    return count;
}

/**
 * @brief Split the next "key=value" line off @p cursor, in place.
 * @return 1 with *key and *value set, 0 when no line is left. A line
 *         without '=' gives an empty value.
 */
static int next_pair(char **cursor, char **key, char **value)
{
    char *line = next_field(cursor, '\n');
    char *eq;

    if (line == NULL) {
        return 0;
    }
    eq = strchr(line, '=');
    *key = line;
    if (eq) {
        *eq = '\0';
        *value = eq + 1;
    } else {
        *value = line + strlen(line);
    }
    return 1;
}

void scan_parse_status(char *reply, link_info_t *out)
{
    char *cursor = reply;
    char *key;
    char *value;

    memset(out, 0, sizeof(*out));
    while (next_pair(&cursor, &key, &value)) {
        if (strcmp(key, "wpa_state") == 0) {
            snprintf(out->wpa_state, sizeof(out->wpa_state), "%s", value);
        } else if (strcmp(key, "bssid") == 0) {
            snprintf(out->bssid, sizeof(out->bssid), "%s", value);
        } else if (strcmp(key, "ssid") == 0) {
            copy_ssid(out->ssid, value);
        } else if (strcmp(key, "freq") == 0) {
            unsigned long f = strtoul(value, NULL, 10);
            out->freq_mhz = (f <= UINT16_MAX) ? (uint16_t)f : 0;
        }
    }
    out->connected = strcmp(out->wpa_state, "COMPLETED") == 0 && out->bssid[0] != '\0';
}

void scan_parse_signal_poll(char *reply, link_info_t *out)
{
    char *cursor = reply;
    char *key;
    char *value;
    char *endp;

    out->has_signal = 0;
    while (next_pair(&cursor, &key, &value)) {
        if (strcmp(key, "RSSI") == 0) {
            long v = strtol(value, &endp, 10);
            if (endp != value && v >= INT16_MIN && v <= INT16_MAX) {
                out->rssi_dbm = (int16_t)v;
                out->has_signal = 1;
            }
        } else if (strcmp(key, "LINKSPEED") == 0) {
            unsigned long v = strtoul(value, &endp, 10);
            if (endp != value && v <= UINT16_MAX) {
                out->linkspeed_mbps = (uint16_t)v;
            }
        }
    }
}

/** Parse "aa:bb:cc:dd:ee:ff" (any case) into @p out. @return 1, or 0 if malformed. */
static int parse_mac(const char *s, unsigned char out[6])
{
    for (size_t i = 0; i < 6; i++) {
        const char *p = s + 3 * i;
        int         v = 0;

        for (int k = 0; k < 2; k++) {
            char c = p[k];
            int  d = (c >= '0' && c <= '9') ? c - '0' :
                     (c >= 'a' && c <= 'f') ? c - 'a' + 10 :
                     (c >= 'A' && c <= 'F') ? c - 'A' + 10 : -1;
            if (d < 0) {
                return 0;
            }
            v = v * 16 + d;
        }
        if (p[2] != (i < 5 ? ':' : '\0')) {
            return 0;
        }
        out[i] = (unsigned char)v;
    }
    return 1;
}

/* Octets 2-5 equal, and the last octet in the same block of 16. Separate
   APs from one vendor usually sit in different blocks. */
static int same_block(const unsigned char a[6], const unsigned char b[6])
{
    return memcmp(a + 1, b + 1, 4) == 0 && (a[5] & 0xF0) == (b[5] & 0xF0);
}

unsigned scan_router_flags(const scan_result_t *e, const link_info_t *link)
{
    unsigned char a[6], b[6];

    if (!link->connected || !parse_mac(e->bssid, a) || !parse_mac(link->bssid, b)) {
        return 0;
    }
    if (memcmp(a, b, sizeof(a)) == 0) {
        return SCAN_OWN | SCAN_SAME_RADIO | SCAN_SAME_ROUTER;
    }
    if (!same_block(a, b) || link->freq_mhz == 0) {
        return 0;
    }
    if (e->freq_mhz == link->freq_mhz) {
        return SCAN_SAME_RADIO | SCAN_SAME_ROUTER;
    }
    return scan_freq_to_band(e->freq_mhz) != scan_freq_to_band(link->freq_mhz)
               ? SCAN_SAME_ROUTER : 0;
}

int scan_is_connected_bssid(const scan_result_t *e, const link_info_t *link)
{
    return (scan_router_flags(e, link) & SCAN_OWN) != 0;
}

int scan_is_same_radio(const scan_result_t *e, const link_info_t *link)
{
    return (scan_router_flags(e, link) & SCAN_SAME_RADIO) != 0;
}

int scan_is_same_router(const scan_result_t *e, const link_info_t *link)
{
    return (scan_router_flags(e, link) & SCAN_SAME_ROUTER) != 0;
}
