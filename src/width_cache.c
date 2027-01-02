#include "width_cache.h"

#include <string.h>

/** The slot holding @p e's reading, or -1. */
static int find_reading(const width_cache_t *c, const scan_result_t *e)
{
    for (int s = 0; s < MAX_SCAN_RESULTS; s++) {
        const width_reading_t *r = &c->readings[s];

        if (r->width_mhz != 0 && r->freq_mhz == e->freq_mhz &&
            strcmp(r->bssid, e->bssid) == 0) {
            return s;
        }
    }
    return -1;
}

/** A free slot, else the oldest whose @p current flag is clear, else -1. */
static int take_slot(const width_cache_t *c, const uint8_t *current)
{
    int oldest = -1;

    for (int s = 0; s < MAX_SCAN_RESULTS; s++) {
        const width_reading_t *r = &c->readings[s];

        if (r->width_mhz == 0) {
            return s;
        }
        if (!current[s] && (oldest < 0 || r->age > c->readings[oldest].age)) {
            oldest = s;
        }
    }
    return oldest;
}

void width_cache_apply(width_cache_t *c, scan_result_t *entries, const uint8_t *read,
                       size_t count)
{
    uint8_t current[MAX_SCAN_RESULTS] = { 0 };   /* slots for an AP in this scan */
    size_t  n = count < MAX_SCAN_RESULTS ? count : MAX_SCAN_RESULTS;
    size_t  i;
    int     s;

    for (i = 0; i < n; i++) {
        s = find_reading(c, &entries[i]);
        if (s >= 0) {
            current[s] = 1;
        }
    }

    for (i = 0; i < n; i++) {
        const scan_result_t *e = &entries[i];

        if (!read[i] || e->ies.width_mhz == 0) {
            continue;
        }
        s = find_reading(c, e);
        if (s < 0) {
            s = take_slot(c, current);
            if (s < 0) {
                continue;
            }
            memcpy(c->readings[s].bssid, e->bssid, sizeof(c->readings[s].bssid));
            c->readings[s].freq_mhz = e->freq_mhz;
            current[s] = 1;
        }
        c->readings[s].width_mhz  = e->ies.width_mhz;
        c->readings[s].center_mhz = e->ies.center_mhz;
        c->readings[s].age        = 0;
    }

    for (i = 0; i < n; i++) {
        if (read[i]) {
            continue;
        }
        s = find_reading(c, &entries[i]);
        if (s >= 0) {
            entries[i].ies.width_mhz  = c->readings[s].width_mhz;
            entries[i].ies.center_mhz = c->readings[s].center_mhz;
        }
    }

    /* Ages are at most WIDTH_CACHE_SCANS after this, so the fill above needs no check. */
    for (s = 0; s < MAX_SCAN_RESULTS; s++) {
        width_reading_t *r = &c->readings[s];

        if (r->width_mhz != 0 && ++r->age > WIDTH_CACHE_SCANS) {
            memset(r, 0, sizeof(*r));
        }
    }
}
