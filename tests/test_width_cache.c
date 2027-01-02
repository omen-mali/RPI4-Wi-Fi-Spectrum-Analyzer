#include "test.h"
#include "width_cache.h"

#include <stdio.h>
#include <string.h>

static width_cache_t cache;
static scan_result_t entries[MAX_SCAN_RESULTS];
static uint8_t       was_read[MAX_SCAN_RESULTS];

/** Entry @p i: AP @p id on @p freq, unread. */
static void entry(size_t i, unsigned id, uint16_t freq)
{
    memset(&entries[i], 0, sizeof(entries[i]));
    snprintf(entries[i].bssid, sizeof(entries[i].bssid), "02:00:00:00:%02x:%02x",
             (id >> 8) & 0xffu, id & 0xffu);
    entries[i].freq_mhz = freq;
    was_read[i] = 0;
}

static void got(size_t i, uint16_t width, uint16_t center)
{
    entries[i].ies.width_mhz  = width;
    entries[i].ies.center_mhz = center;
    was_read[i] = 1;
}

static void scan(size_t count)
{
    width_cache_apply(&cache, entries, was_read, count);
}

static void check_width(size_t i, uint16_t width, uint16_t center)
{
    CHECK_EQ_INT(entries[i].ies.width_mhz, width);
    CHECK_EQ_INT(entries[i].ies.center_mhz, center);
}

static void test_cache_reuses_skipped(void)
{
    memset(&cache, 0, sizeof(cache));
    entry(0, 1, 5180);
    got(0, 80, 5210);
    entries[0].ies.has_load = 1;
    entries[0].ies.stations = 3;
    entry(1, 2, 2412);
    got(1, 40, 2422);
    scan(2);
    check_width(0, 80, 5210);
    CHECK_EQ_INT(entries[0].ies.stations, 3);

    entry(0, 1, 5180);
    entry(1, 2, 2412);
    scan(2);
    check_width(0, 80, 5210);
    CHECK_EQ_INT(entries[0].ies.has_load, 0);   /* the load is never cached */
    check_width(1, 40, 2422);

    entry(0, 1, 5180);
    got(0, 40, 5190);
    scan(1);
    entry(0, 1, 5180);
    entries[0].ies.has_load = 1;                /* answered with a load, no width */
    entries[0].ies.stations = 7;
    scan(1);
    check_width(0, 40, 5190);
    CHECK_EQ_INT(entries[0].ies.has_load, 1);
    CHECK_EQ_INT(entries[0].ies.stations, 7);
}

static void test_cache_other_frequency_no_reuse(void)
{
    memset(&cache, 0, sizeof(cache));
    entry(0, 1, 5180);
    got(0, 80, 5210);
    scan(1);

    entry(0, 1, 5745);
    scan(1);
    check_width(0, 0, 0);

    entry(0, 1, 5180);
    scan(1);
    check_width(0, 80, 5210);
}

static void test_cache_expires_after_6_scans_while_visible(void)
{
    memset(&cache, 0, sizeof(cache));
    entry(0, 1, 5180);
    got(0, 80, 5210);
    scan(1);
    for (int n = 1; n <= WIDTH_CACHE_SCANS; n++) {
        entry(0, 1, 5180);
        scan(1);
        CHECK_EQ_INT(entries[0].ies.width_mhz, 80);
    }
    entry(0, 1, 5180);
    scan(1);
    check_width(0, 0, 0);

    entry(0, 1, 5180);
    got(0, 160, 5250);
    scan(1);
    entry(0, 1, 5180);
    scan(1);
    check_width(0, 160, 5250);
}

static void test_cache_full_drops_oldest_not_current(void)
{
    const size_t others = MAX_SCAN_RESULTS - 2;
    size_t       j;

    memset(&cache, 0, sizeof(cache));
    entry(0, 1, 5180);
    got(0, 80, 5210);
    entry(1, 2, 5180);
    got(1, 80, 5210);
    scan(2);
    for (j = 0; j < others; j++) {
        entry(j, (unsigned)(100 + j), 5745);
        got(j, 80, 5775);
    }
    scan(others);                               /* the table is full */
    entry(0, 2, 5180);
    got(0, 40, 5190);
    scan(1);

    /* AP 1's reading is the oldest but current, AP 2's the first that isn't,
       and AP 100's the oldest that isn't. AP 500 has none. */
    entry(0, 1, 5180);
    for (j = 1; j < others; j++) {
        entry(j, (unsigned)(100 + j), 5745);
    }
    entry(others, 500, 2437);
    entry(MAX_SCAN_RESULTS - 1, 999, 2412);
    got(MAX_SCAN_RESULTS - 1, 40, 2422);
    scan(MAX_SCAN_RESULTS);
    check_width(0, 80, 5210);
    check_width(others, 0, 0);

    entry(0, 2, 5180);
    entry(1, 100, 5745);
    entry(2, 999, 2412);
    scan(3);
    check_width(0, 40, 5190);
    check_width(1, 0, 0);
    check_width(2, 40, 2422);
}

/** Two rows for one AP in one scan, the read one at @p read_row (0 or 1). */
static void duplicate_rows(size_t read_row)
{
    const size_t other = 1 - read_row;

    memset(&cache, 0, sizeof(cache));
    entry(0, 1, 5180);
    got(0, 80, 5210);
    scan(1);

    entry(0, 1, 5180);
    entry(1, 1, 5180);
    got(read_row, 40, 5190);
    entries[read_row].ies.stations = 4;
    entries[other].ies.stations    = 6;
    scan(2);
    check_width(0, 40, 5190);
    check_width(1, 40, 5190);
    CHECK_EQ_INT(entries[read_row].ies.stations, 4);
    CHECK_EQ_INT(entries[other].ies.stations, 6);

    entry(0, 1, 5180);
    scan(1);
    check_width(0, 40, 5190);
}

static void test_cache_duplicate_rows_take_the_new_read(void)
{
    duplicate_rows(1);
    duplicate_rows(0);
}

static void test_cache_unknown_stays_unknown(void)
{
    memset(&cache, 0, sizeof(cache));
    entry(0, 1, 5180);
    entry(1, 2, 5180);
    got(1, 80, 5210);
    scan(2);
    check_width(0, 0, 0);

    entry(0, 1, 5180);
    scan(1);
    check_width(0, 0, 0);
}

int main(void)
{
    RUN(test_cache_reuses_skipped);
    RUN(test_cache_other_frequency_no_reuse);
    RUN(test_cache_expires_after_6_scans_while_visible);
    RUN(test_cache_full_drops_oldest_not_current);
    RUN(test_cache_duplicate_rows_take_the_new_read);
    RUN(test_cache_unknown_stays_unknown);
    return test_finish();
}
