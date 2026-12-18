#include "ap_ies.h"

#include <string.h>
#include <strings.h>

#define IE_BSS_LOAD   11
#define IE_HT_OP      61
#define IE_VHT_OP     192
#define IE_EXTENSION  255
#define EXT_HE_OP     36

#define FREQ_5GHZ_MIN 5000
#define FREQ_24_MIN   2412
#define FREQ_24_MAX   2472

static const unsigned ch_40[]  = {38, 46, 54, 62, 102, 110, 118, 126, 134, 142, 151, 159};
static const unsigned ch_80[]  = {42, 58, 106, 122, 138, 155};
static const unsigned ch_160[] = {50, 114};

/** The VHT Operation Information fields. */
typedef struct {
    int      present;
    unsigned width;
    unsigned ccfs0;
    unsigned ccfs1;
} vht_info_t;

static int hex_val(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

/** Byte @p i of the element list. The digits must have been checked. */
static unsigned byte_at(const char *hex, size_t i)
{
    return (unsigned)(hex_val(hex[2 * i]) * 16 + hex_val(hex[2 * i + 1]));
}

static int in_list(const unsigned *list, size_t n, unsigned ch)
{
    for (size_t i = 0; i < n; i++) {
        if (list[i] == ch) {
            return 1;
        }
    }
    return 0;
}

/** Channel number of any 2.4 or 5 GHz frequency. scan_freq_to_channel() gives 0 off its tables. */
static int channel_of(int freq)
{
    if (freq == 2484) {
        return 14;
    }
    return freq < FREQ_5GHZ_MIN ? (freq - 2407) / 5 : (freq - FREQ_5GHZ_MIN) / 5;
}

static int freq_in_24(int freq)
{
    return freq >= FREQ_24_MIN && freq <= FREQ_24_MAX;
}

/** Whether a @p width channel centred on @p center is real and holds @p primary. */
static int placed(int primary, int width, int center)
{
    int dist = primary > center ? primary - center : center - primary;

    if (width == 20) {
        return center == primary;
    }
    if (primary < FREQ_5GHZ_MIN) {
        return width == 40 && dist == 10 && freq_in_24(primary)
               && freq_in_24(2 * center - primary);
    }
    if (center < FREQ_5GHZ_MIN || (center - FREQ_5GHZ_MIN) % 5 != 0 || dist > width / 2 - 10) {
        return 0;
    }
    unsigned ch = (unsigned)(center - FREQ_5GHZ_MIN) / 5;
    switch (width) {
    case 40:  return in_list(ch_40, sizeof(ch_40) / sizeof(ch_40[0]), ch);
    case 80:  return in_list(ch_80, sizeof(ch_80) / sizeof(ch_80[0]), ch);
    case 160: return in_list(ch_160, sizeof(ch_160) / sizeof(ch_160[0]), ch);
    default:  return 0;
    }
}

/** Width and centre from a VHT width byte, 0 width for unknown. */
static void vht_channel(const vht_info_t *v, unsigned ccfs2, int *width, int *center)
{
    unsigned s1 = v->ccfs1 ? v->ccfs1 : ccfs2;
    unsigned gap = s1 > v->ccfs0 ? s1 - v->ccfs0 : v->ccfs0 - s1;
    unsigned seg = v->ccfs0;

    switch (v->width) {
    case 1:
        if (s1 == 0 || gap > 16) {
            *width = 80;
        } else if (gap == 8) {
            *width = 160;
            seg = s1;
        } else {
            *width = 0;
        }
        break;
    case 2:  *width = 160; break;
    case 3:  *width = 80; break;
    default: *width = 0; break;
    }
    *center = FREQ_5GHZ_MIN + 5 * (int)seg;
}

int ap_ies_parse(const char *hex, size_t hex_len, uint16_t primary_freq, ap_ies_t *out)
{
    size_t     n = hex_len / 2;
    size_t     pos = 0;
    int        ht_len = -1;           /* -1: no HT Operation element */
    unsigned   ht_ch = 0;
    unsigned   ht_b1 = 0;
    unsigned   ht_ccfs2 = 0;
    vht_info_t vht = {0, 0, 0, 0};
    vht_info_t he_vht = {0, 0, 0, 0};
    ap_ies_t   r;
    int        width;
    int        center;
    int        primary = primary_freq;
    int        contradicted = 0;      /* the HT element names another primary */

    memset(out, 0, sizeof(*out));
    memset(&r, 0, sizeof(r));
    if (n == 0 || hex_len % 2 != 0) {
        return -1;
    }
    for (size_t i = 0; i < hex_len; i++) {
        if (hex_val(hex[i]) < 0) {
            return -1;
        }
    }

    while (pos < n) {
        unsigned id;
        size_t   len;
        size_t   body;

        if (n - pos < 2) {
            return -1;
        }
        id   = byte_at(hex, pos);
        len  = byte_at(hex, pos + 1);
        body = pos + 2;
        if (n - body < len) {
            return -1;
        }

        if (id == IE_HT_OP && ht_len < 0) {
            ht_len = (int)len;
            if (len >= 2) {
                ht_ch = byte_at(hex, body);
                ht_b1 = byte_at(hex, body + 1);
            }
            if (len >= 4) {
                ht_ccfs2 = ((byte_at(hex, body + 2) | byte_at(hex, body + 3) << 8) >> 5) & 0xff;
            }
        } else if (id == IE_VHT_OP && len >= 3 && !vht.present) {
            vht.present = 1;
            vht.width = byte_at(hex, body);
            vht.ccfs0 = byte_at(hex, body + 1);
            vht.ccfs1 = byte_at(hex, body + 2);
        } else if (id == IE_EXTENSION && len >= 1 && byte_at(hex, body) == EXT_HE_OP) {
            /* extension, 3 parameter bytes, colour, MCS set (2), then VHT info */
            if (len >= 10 && (byte_at(hex, body + 2) & 0x40) != 0 && !he_vht.present) {
                he_vht.present = 1;
                he_vht.width = byte_at(hex, body + 7);
                he_vht.ccfs0 = byte_at(hex, body + 8);
                he_vht.ccfs1 = byte_at(hex, body + 9);
            }
        } else if (id == IE_BSS_LOAD && len >= 5 && !r.has_load) {
            r.has_load = 1;
            r.stations = (uint16_t)(byte_at(hex, body) | byte_at(hex, body + 1) << 8);
            r.utilization_pct = (uint8_t)((byte_at(hex, body + 2) * 100 + 127) / 255);
        }
        pos = body + len;
    }

    /* HT first, and a VHT element on 5 GHz overrides it */
    if (ht_len < 0) {
        width = 20;
        center = primary;
    } else if (ht_len < 2) {
        width = 0;
        center = 0;
    } else if ((int)ht_ch != channel_of(primary)) {
        width = 0;
        center = 0;
        contradicted = 1;
    } else {
        unsigned offset = ht_b1 & 3;

        width = 20;
        center = primary;
        if ((ht_b1 & 4) != 0 && (offset == 1 || offset == 3)) {
            width = 40;
            center = offset == 1 ? primary + 10 : primary - 10;
        }
    }
    if (primary >= FREQ_5GHZ_MIN && !contradicted) {
        const vht_info_t *v = vht.present ? &vht : &he_vht;

        if (v->present && v->width != 0) {
            vht_channel(v, ht_ccfs2, &width, &center);
        }
    }
    if (width != 0 && placed(primary, width, center)) {
        r.width_mhz = (uint16_t)width;
        r.center_mhz = (uint16_t)center;
    }

    *out = r;
    return 0;
}

int ap_ies_from_bss_reply(char *reply, const char *bssid, uint16_t primary_freq,
                          ap_ies_t *out)
{
    char       *cursor = reply;
    const char *ie = NULL;
    int         bssid_match = 0;

    memset(out, 0, sizeof(*out));
    while (cursor != NULL && *cursor != '\0') {
        char *line = cursor;
        char *end = strchr(line, '\n');

        if (end) {
            *end = '\0';
            cursor = end + 1;
        } else {
            cursor = NULL;
        }
        if (strncmp(line, "bssid=", 6) == 0) {
            bssid_match = strcasecmp(line + 6, bssid) == 0;
        } else if (strncmp(line, "ie=", 3) == 0) {
            ie = line + 3;
        }
    }
    if (!bssid_match || ie == NULL) {
        return -1;
    }
    return ap_ies_parse(ie, strlen(ie), primary_freq, out);
}
