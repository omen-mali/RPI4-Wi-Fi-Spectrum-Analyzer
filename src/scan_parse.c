/**
 * @file scan_parse.c
 * @brief wpa_supplicant reply parsing (see scan_parse.h).
 *
 * A SCAN_RESULTS reply is a header line, then one tab-separated row per AP,
 * with an empty SSID for a hidden network:
 *
 *     bssid / frequency / signal level / flags / ssid
 *     00:11:22:33:44:55\t2412\t-45\t[WPA2-PSK-CCMP][ESS]\tMyNetwork
 */

#include "scan_parse.h"
#include "channel_table.h"
#include "logger.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

uint8_t scan_freq_to_channel(uint16_t freq_mhz)
{
    const channel_info_t *c = channel_table_find(freq_mhz);
    return c ? c->channel_number : 0;
}

wifi_band_t scan_freq_to_band(uint16_t freq_mhz)
{
    const channel_info_t *c = channel_table_find(freq_mhz);
    return c ? c->band : BAND_UNKNOWN;
}

int scan_freq_is_5ghz_side(uint16_t freq_mhz)
{
    return freq_mhz >= 5000;
}

/**
 * @brief Split off the next delimiter-separated field, in place.
 *
 * Unlike strtok_r(), this keeps empty fields, so a hidden network's empty SSID
 * column isn't lost.
 *
 * @param cursor  Start of the remaining text. Moved past the delimiter, or set
 *                to NULL with the last field.
 * @return The field, or NULL if none is left.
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

size_t scan_parse_results(char *response,
                          scan_result_t *results,
                          size_t max_results)
{
    char  *cursor = response;
    char  *line;
    size_t count = 0;

    /* the header line */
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
        memset(&r->ies, 0, sizeof(r->ies));
        snprintf(r->bssid, sizeof(r->bssid), "%s", bssid);
        copy_ssid(r->ssid, ssid ? ssid : "");
        r->freq_mhz   = (uint16_t)freq_val;
        r->signal_dbm = (int8_t)level_val;
        r->channel    = scan_freq_to_channel(r->freq_mhz);
        r->band       = scan_freq_to_band(r->freq_mhz);
        if (r->band == BAND_UNKNOWN) {
            LOG_WRN("Unknown frequency: %u MHz", r->freq_mhz);
        }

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

int scan_parse_bssid(const char *bssid, unsigned char out[6])
{
    return parse_mac(bssid, out);
}

int scan_block_equal(const unsigned char a[6], const unsigned char b[6])
{
    return same_block(a, b);
}

int scan_same_block(const char *bssid_a, const char *bssid_b)
{
    unsigned char a[6], b[6];

    return parse_mac(bssid_a, a) && parse_mac(bssid_b, b) && same_block(a, b);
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
    return scan_freq_is_5ghz_side(e->freq_mhz) != scan_freq_is_5ghz_side(link->freq_mhz)
               ? SCAN_SAME_ROUTER : 0;
}

int scan_is_same_router(const scan_result_t *e, const link_info_t *link)
{
    return (scan_router_flags(e, link) & SCAN_SAME_ROUTER) != 0;
}
