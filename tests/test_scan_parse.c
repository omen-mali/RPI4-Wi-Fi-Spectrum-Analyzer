/**
 * @file test_scan_parse.c
 * @brief Reply parsing, frequency mapping and router matching (scan_parse.c).
 */

#include "channel_table.h"
#include "log_capture.h"
#include "scan_parse.h"
#include "test.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/** A reply buffer the size of the scanner's (WPA_REPLY_BUF_SIZE). */
typedef struct { char text[4096]; } reply_t;

/** Load tests/fixtures/scan/<name> into r, NUL-terminated. Aborts if missing. */
static void load(reply_t *r, const char *name)
{
    char path[512];
    snprintf(path, sizeof(path), "%s/scan/%s", FIXTURE_DIR, name);
    FILE *f = fopen(path, "rb");
    if (!f) {
        fprintf(stderr, "cannot open fixture %s\n", path);
        exit(2);
    }
    size_t n = fread(r->text, 1, sizeof(r->text) - 1, f);
    fclose(f);
    r->text[n] = '\0';
}

static scan_result_t results[MAX_SCAN_RESULTS];

/** Parse fixture @p name into results[] (pre-filled with garbage), return the count. */
static size_t parse_fixture(const char *name, size_t max)
{
    reply_t r;
    load(&r, name);
    memset(results, 0xA5, sizeof(results));   /* garbage, to catch unset fields */
    return scan_parse_results(r.text, results, max);
}

static void test_parse_basic(void)
{
    size_t n = parse_fixture("basic.txt", MAX_SCAN_RESULTS);
    CHECK_EQ_INT(n, 8);
    CHECK_STR(results[0].bssid, "02:00:00:00:00:10");
    CHECK_STR(results[0].ssid, "net-01");
    CHECK_EQ_INT(results[0].freq_mhz, 2412);
    CHECK_EQ_INT(results[0].channel, 1);
    CHECK_EQ_INT(results[0].band, BAND_2_4_GHZ);
    CHECK_EQ_INT(results[0].signal_dbm, -45);
    CHECK_STR(results[3].ssid, "");               /* hidden network */
    CHECK_EQ_INT(results[7].channel, 149);
    CHECK_EQ_INT(results[7].band, BAND_5_GHZ);
    for (size_t i = 0; i < n; i++) {
        const ap_ies_t *ies = &results[i].ies;
        CHECK_EQ_INT(ies->width_mhz + ies->center_mhz + ies->has_load
                     + ies->utilization_pct + ies->stations, 0);
    }
}

static void test_parse_empty(void)
{
    CHECK_EQ_INT(parse_fixture("empty.txt", MAX_SCAN_RESULTS), 0);
}

static void test_parse_malformed(void)
{
    size_t n = parse_fixture("malformed.txt", MAX_SCAN_RESULTS);
    CHECK_EQ_INT(n, 2);
    CHECK_STR(results[0].bssid, "02:00:00:00:01:05");
    CHECK_EQ_INT(results[0].signal_dbm, -61);
    CHECK_STR(results[1].bssid, "02:00:00:00:01:06");
    CHECK_EQ_INT(results[1].channel, 36);
}

static void test_parse_unknown_freq(void)
{
    size_t n = parse_fixture("unknown-freq.txt", MAX_SCAN_RESULTS);
    CHECK_EQ_INT(n, 3);
    CHECK_EQ_INT(results[0].channel, 14);
    CHECK_EQ_INT(results[0].band, BAND_2_4_GHZ);
    CHECK_EQ_INT(results[1].channel, 0);          /* 4940 */
    CHECK_EQ_INT(results[1].band, BAND_UNKNOWN);
    CHECK_EQ_INT(results[2].channel, 0);          /* 5955 */
    CHECK_EQ_INT(results[2].band, BAND_UNKNOWN);
    CHECK_EQ_INT(scan_freq_to_channel(5825), 165);
    CHECK_EQ_INT(scan_freq_to_channel(2472), 13);
}

static void test_freq_lookup(void)
{
    CHECK_EQ_INT(scan_freq_to_channel(2484), 14);
    CHECK_EQ_INT(scan_freq_to_band(2484), BAND_2_4_GHZ);
    /* Every row, written out here so the table isn't compared with itself. */
    for (int ch = 1; ch <= 13; ch++) {
        CHECK_EQ_INT(scan_freq_to_channel((uint16_t)(2407 + 5 * ch)), ch);
        CHECK_EQ_INT(scan_freq_to_band((uint16_t)(2407 + 5 * ch)), BAND_2_4_GHZ);
    }
    static const int first_5[] = { 36, 100, 149 };
    static const int last_5[]  = { 64, 144, 177 };
    for (size_t r = 0; r < 3; r++) {
        for (int ch = first_5[r]; ch <= last_5[r]; ch += 4) {
            CHECK_EQ_INT(scan_freq_to_channel((uint16_t)(5000 + 5 * ch)), ch);
            CHECK_EQ_INT(scan_freq_to_band((uint16_t)(5000 + 5 * ch)), BAND_5_GHZ);
        }
    }
    CHECK_EQ_INT(channel_table_24_count, 14);
    CHECK_EQ_INT(channel_table_5_count, 28);
    /* Not channel centres: off-grid, 4.9 GHz, a 40 MHz centre, above the table, 6 GHz. */
    static const uint16_t unknown[] = { 2413, 2407, 2477, 4940, 5190, 5905, 5955 };
    for (size_t i = 0; i < sizeof(unknown) / sizeof(unknown[0]); i++) {
        CHECK_EQ_INT(scan_freq_to_channel(unknown[i]), 0);
        CHECK_EQ_INT(scan_freq_to_band(unknown[i]), BAND_UNKNOWN);
    }
}

/* The analyzer gives a tie to the lower channel by scoring in table order. */
static void test_channel_tables_ascend(void)
{
    for (size_t i = 1; i < channel_table_24_count; i++) {
        CHECK(channel_table_24[i].channel_number > channel_table_24[i - 1].channel_number);
    }
    for (size_t i = 1; i < channel_table_5_count; i++) {
        CHECK(channel_table_5[i].channel_number > channel_table_5[i - 1].channel_number);
    }
}

/** Lines of @p log that contain @p needle (and @p level, if not NULL). */
static size_t count_lines(const char *log, const char *needle, const char *level)
{
    size_t n = 0;

    while (*log) {
        const char *end = strchr(log, '\n');
        size_t      len = end ? (size_t)(end - log) : strlen(log);
        char        line[256];

        snprintf(line, sizeof(line), "%.*s", (int)len, log);
        n += strstr(line, needle) != NULL && (!level || strstr(line, level) != NULL);
        log += len + (end ? 1 : 0);
    }
    return n;
}

static void test_parse_warns_once_per_unknown_row(void)
{
    char reply[] =
        "bssid / frequency / signal level / flags / ssid\n"
        "02:00:00:00:04:01\t2412\t-50\t[ESS]\ta\n"
        "02:00:00:00:04:02\t2413\t-50\t[ESS]\tb\n"
        "02:00:00:00:04:06\t2413\t-50\t[ESS]\tf\n"
        "02:00:00:00:04:03\t5190\t-50\t[ESS]\tc\n"
        "02:00:00:00:04:04\t5955\t-50\t[ESS]\td\n"
        "02:00:00:00:04:05\t5180\t-50\t[ESS]\te\n";

    log_capture_begin();
    CHECK_EQ_INT(scan_parse_results(reply, results, MAX_SCAN_RESULTS), 6);
    const char *log = log_capture_end();

    CHECK_EQ_INT(count_lines(log, "Unknown frequency: 2413 MHz", NULL), 2);
    CHECK_EQ_INT(count_lines(log, "Unknown frequency: 5190 MHz", NULL), 1);
    CHECK_EQ_INT(count_lines(log, "Unknown frequency: 5955 MHz", NULL), 1);
    CHECK_EQ_INT(count_lines(log, "Unknown frequency", NULL), 4);
    CHECK_EQ_INT(count_lines(log, "Unknown frequency", "WARN"), 4);
}

static void test_parse_truncated_4096(void)
{
    /* A reply cut at the scanner's 4096-byte buffer (4095 bytes + NUL) in
       the middle of a row. */
    reply_t r;
    load(&r, "truncated-4096.txt");
    CHECK_EQ_INT(strlen(r.text), 4095);

    size_t complete = 0;
    for (const char *p = r.text; (p = strchr(p, '\n')) != NULL; p++) {
        complete++;
    }
    complete -= 1;                                /* the header line */

    memset(results, 0xA5, sizeof(results));
    size_t n = scan_parse_results(r.text, results, MAX_SCAN_RESULTS);
    CHECK(n == complete || n == complete + 1);    /* partial row: skipped or whole-looking */
    for (size_t i = 0; i < n; i++) {
        CHECK_EQ_INT(strnlen(results[i].bssid, sizeof(results[i].bssid)), 17);
        CHECK(results[i].channel != 0);           /* a known frequency */
        CHECK(memchr(results[i].ssid, '\0', sizeof(results[i].ssid)) != NULL);
    }
}

static void test_parse_escaped_and_long_ssid(void)
{
    /* wpa_supplicant escapes tabs and non-ASCII bytes in the SSID column
       as text, those must stay one field. */
    size_t n = parse_fixture("escaped.txt", MAX_SCAN_RESULTS);
    CHECK_EQ_INT(n, 5);
    CHECK_STR(results[0].ssid, "a\\tb");
    CHECK_STR(results[1].ssid, "\\xe2\\x9c\\x93");
    CHECK_EQ_INT(strlen(results[2].ssid), MAX_SSID_LEN - 1);
    CHECK_EQ_INT(results[2].ssid[0], 'L');
    CHECK_STR(results[3].bssid, "02:00:00:00:02:04");   /* next row still parses */
    CHECK_EQ_INT(results[3].freq_mhz, 5180);
    CHECK_STR(results[4].ssid, "net\\\"q");             /* wpa_supplicant escapes '"' */
}

static void test_parse_max_results(void)
{
    CHECK_EQ_INT(parse_fixture("basic.txt", 3), 3);
    CHECK_STR(results[2].bssid, "02:00:00:00:00:30");
}

static void parse_status_fixture(const char *name, link_info_t *link)
{
    reply_t r;
    load(&r, name);
    memset(link, 0xA5, sizeof(*link));   /* catch fields the parser fails to clear */
    scan_parse_status(r.text, link);
}

/** Parse the inline STATUS @p text into @p link (pre-filled with garbage). */
static void parse_status_text(const char *text, link_info_t *link)
{
    reply_t r;
    snprintf(r.text, sizeof(r.text), "%s", text);
    memset(link, 0xA5, sizeof(*link));
    scan_parse_status(r.text, link);
}

static const char *parsed_row_ssid(const char *ssid)
{
    reply_t r;
    snprintf(r.text, sizeof(r.text),
             "bssid / frequency / signal level / flags / ssid\n"
             "02:00:00:00:00:01\t2412\t-45\t[ESS]\t%s\n", ssid);
    memset(results, 0xA5, sizeof(results));
    CHECK_EQ_INT(scan_parse_results(r.text, results, MAX_SCAN_RESULTS), 1);
    return results[0].ssid;
}

static void test_status_completed(void)
{
    link_info_t link;
    parse_status_fixture("status-completed.txt", &link);
    CHECK_EQ_INT(link.connected, 1);
    CHECK_STR(link.bssid, "02:00:00:00:00:60");
    CHECK_STR(link.ssid, "net-06");
    CHECK_EQ_INT(link.freq_mhz, 2462);
    CHECK_STR(link.wpa_state, "COMPLETED");
    CHECK_EQ_INT(link.has_signal, 0);
}

static void test_status_scanning(void)
{
    link_info_t link;
    parse_status_fixture("status-scanning.txt", &link);
    CHECK_EQ_INT(link.connected, 0);
    CHECK_STR(link.bssid, "");
    CHECK_STR(link.wpa_state, "SCANNING");
}

static void test_status_fail_clears_everything(void)
{
    static const char *replies[] = { "FAIL\n", "UNKNOWN COMMAND\n" };
    link_info_t zero;

    memset(&zero, 0, sizeof(zero));
    for (size_t i = 0; i < 2; i++) {
        link_info_t link;
        parse_status_fixture("status-completed.txt", &link);
        link.has_signal = 1;
        link.rssi_dbm = -65;
        link.linkspeed_mbps = 72;
        parse_status_text(replies[i], &link);
        CHECK(memcmp(&link, &zero, sizeof(link)) == 0);
    }
}

static void test_status_handshake_with_bssid_not_connected(void)
{
    link_info_t link;
    parse_status_text("bssid=02:00:00:00:00:06\nfreq=2462\nwpa_state=4WAY_HANDSHAKE\n", &link);
    CHECK_EQ_INT(link.connected, 0);
    CHECK_STR(link.bssid, "02:00:00:00:00:06");
    CHECK_STR(link.wpa_state, "4WAY_HANDSHAKE");
}

static void test_status_completed_without_bssid_not_connected(void)
{
    link_info_t link;
    parse_status_text("freq=2462\nssid=net-06\nwpa_state=COMPLETED\n", &link);
    CHECK_EQ_INT(link.connected, 0);
}

static void test_status_ssid_with_equals(void)
{
    link_info_t link;
    parse_status_text("bssid=02:00:00:00:00:06\nssid=a=b\\x01\nwpa_state=COMPLETED\n", &link);
    CHECK_STR(link.ssid, "a=b\\x01");
    CHECK_EQ_INT(link.connected, 1);
}

static void test_status_long_values_truncate(void)
{
    char        text[256];
    link_info_t link;

    snprintf(text, sizeof(text),
             "bssid=02:00:00:00:00:06:07:08\nssid=%s\nwpa_state=%s\n",
             "0123456789012345678901234567890123456789012345678901234567890123",
             "STATE_NAME_LONGER_THAN_THE_BUFFER");
    parse_status_text(text, &link);
    CHECK_EQ_INT(strlen(link.ssid), MAX_SSID_LEN - 1);
    CHECK_EQ_INT(strlen(link.bssid), BSSID_STR_LEN - 1);
    CHECK_EQ_INT(strlen(link.wpa_state), WPA_STATE_MAX - 1);
}

static void test_ssid_truncation_drops_partial_escape(void)
{
    link_info_t link;

    /* 30 letters + "\x01": cut at 32 would leave "\x" */
    CHECK_STR(parsed_row_ssid("abcdefghijklmnopqrstuvwxyzABCD\\x01"),
              "abcdefghijklmnopqrstuvwxyzABCD");
    /* 28 letters + "\x01" fits exactly */
    CHECK_STR(parsed_row_ssid("abcdefghijklmnopqrstuvwxyzAB\\x01"),
              "abcdefghijklmnopqrstuvwxyzAB\\x01");
    /* 31 letters + an escaped backslash: only half of it fits */
    CHECK_STR(parsed_row_ssid("abcdefghijklmnopqrstuvwxyzABCDE\\\\"),
              "abcdefghijklmnopqrstuvwxyzABCDE");
    /* 30 letters + an escaped backslash fits exactly */
    CHECK_STR(parsed_row_ssid("abcdefghijklmnopqrstuvwxyzABCD\\\\"),
              "abcdefghijklmnopqrstuvwxyzABCD\\\\");
    parse_status_text("ssid=abcdefghijklmnopqrstuvwxyzABC\\x01\n", &link);
    CHECK_STR(link.ssid, "abcdefghijklmnopqrstuvwxyzABC");
}

static void test_signal_poll(void)
{
    reply_t     r;
    link_info_t link;
    parse_status_fixture("status-completed.txt", &link);
    link.freq_mhz = 5180;                    /* must survive FREQUENCY=2462 */
    load(&r, "signal-poll.txt");
    scan_parse_signal_poll(r.text, &link);
    CHECK_EQ_INT(link.has_signal, 1);
    CHECK_EQ_INT(link.rssi_dbm, -65);
    CHECK_EQ_INT(link.linkspeed_mbps, 72);
    CHECK_EQ_INT(link.connected, 1);
    CHECK_STR(link.bssid, "02:00:00:00:00:60");
    CHECK_STR(link.ssid, "net-06");
    CHECK_STR(link.wpa_state, "COMPLETED");
    CHECK_EQ_INT(link.freq_mhz, 5180);
}

static void test_signal_poll_fail_clears_signal(void)
{
    reply_t     r;
    char        fail[] = "FAIL\n";
    link_info_t link;
    memset(&link, 0, sizeof(link));
    load(&r, "signal-poll.txt");
    scan_parse_signal_poll(r.text, &link);
    CHECK_EQ_INT(link.has_signal, 1);
    scan_parse_signal_poll(fail, &link);
    CHECK_EQ_INT(link.has_signal, 0);
}

static void test_signal_poll_bad_numbers(void)
{
    static const char *bad[] = { "RSSI=abc\nLINKSPEED=x\n", "RSSI=99999\nLINKSPEED=99999999\n" };

    for (size_t i = 0; i < 2; i++) {
        char        text[64];
        link_info_t link;
        memset(&link, 0, sizeof(link));
        snprintf(text, sizeof(text), "%s", bad[i]);
        scan_parse_signal_poll(text, &link);
        CHECK_EQ_INT(link.has_signal, 0);
        CHECK_EQ_INT(link.linkspeed_mbps, 0);
    }
}

static int has_flag(const scan_result_t *e, const link_info_t *link, unsigned flag)
{
    return (scan_router_flags(e, link) & flag) != 0;
}

static void test_same_radio(void)
{
    static const struct { const char *bssid; uint16_t freq; int want; } cases[] = {
        { "02:00:00:00:00:06", 2462, 1 },   /* the connected AP */
        { "02:00:00:00:00:06", 5180, 1 },   /* the same BSSID wherever it's seen */
        { "06:00:00:00:00:06", 2462, 1 },   /* first octet differs */
        { "02:00:00:00:00:07", 2462, 1 },   /* last octet differs */
        { "06:00:00:00:00:07", 2462, 1 },   /* both */
        { "02:00:00:11:22:06", 2462, 0 },   /* middle octets differ */
        { "02:00:00:00:00:0f", 2462, 1 },   /* the last of its block of 16 */
        { "02:00:00:00:00:16", 2462, 0 },   /* the next block: another radio */
        { "02:00:00:00:01:06", 2462, 0 },   /* octet 5 differs */
        { "02:00:00:00:00:07", 2437, 0 },   /* another frequency */
        { "02:00:00:00:00", 2462, 0 },      /* malformed */
        { "gg:00:00:00:00:07", 2462, 0 },   /* not hex */
        { "02-00:00:00:00:07", 2462, 0 },   /* wrong separator */
    };
    link_info_t link;
    scan_result_t e;

    memset(&link, 0, sizeof(link));
    link.connected = 1;
    link.freq_mhz  = 2462;
    snprintf(link.bssid, sizeof(link.bssid), "02:00:00:00:00:06");
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        memset(&e, 0, sizeof(e));
        snprintf(e.bssid, sizeof(e.bssid), "%s", cases[i].bssid);
        e.freq_mhz = cases[i].freq;
        TEST_RECORD_(has_flag(&e, &link, SCAN_SAME_RADIO) == cases[i].want,
                     "case %zu: %s @ %u", i, cases[i].bssid, (unsigned)cases[i].freq);
    }

    snprintf(e.bssid, sizeof(e.bssid), "02:00:00:00:00:0A");
    e.freq_mhz = 2462;
    snprintf(link.bssid, sizeof(link.bssid), "02:00:00:00:00:0a");
    CHECK_EQ_INT(has_flag(&e, &link, SCAN_SAME_RADIO), 1);
    snprintf(e.bssid, sizeof(e.bssid), "02:0A:00:00:00:0b");    /* a guest, middle in caps */
    snprintf(link.bssid, sizeof(link.bssid), "02:0a:00:00:00:0a");
    CHECK_EQ_INT(has_flag(&e, &link, SCAN_SAME_RADIO), 1);
    snprintf(link.bssid, sizeof(link.bssid), "02:00:00:00:00:0a");

    e.freq_mhz = 0;
    link.freq_mhz = 0;                 /* no frequency on either side: only the exact BSSID */
    snprintf(e.bssid, sizeof(e.bssid), "02:00:00:00:00:0b");
    CHECK_EQ_INT(has_flag(&e, &link, SCAN_SAME_RADIO), 0);
    snprintf(e.bssid, sizeof(e.bssid), "02:00:00:00:00:0a");
    CHECK_EQ_INT(has_flag(&e, &link, SCAN_SAME_RADIO), 1);

    link.connected = 0;
    CHECK_EQ_INT(has_flag(&e, &link, SCAN_SAME_RADIO), 0);
}

static unsigned flags_for(uint16_t link_freq, uint16_t entry_freq)
{
    link_info_t   link = { .connected = 1, .freq_mhz = link_freq };
    scan_result_t e    = { .freq_mhz = entry_freq };

    snprintf(link.bssid, sizeof(link.bssid), "02:00:00:00:01:10");
    snprintf(e.bssid, sizeof(e.bssid), "02:00:00:00:01:11");
    return scan_router_flags(&e, &link);
}

static void test_router_flags_use_the_physical_band(void)
{
    /* Same block throughout. Only the side of 5000 MHz decides the other radio. */
    CHECK_EQ_INT(flags_for(5905, 5180), 0);
    CHECK_EQ_INT(flags_for(5905, 2412), SCAN_SAME_ROUTER);
    CHECK_EQ_INT(flags_for(2412, 4940), 0);
    CHECK_EQ_INT(flags_for(5180, 4940), SCAN_SAME_ROUTER);
    CHECK_EQ_INT(flags_for(5180, 5955), 0);
    CHECK_EQ_INT(flags_for(2412, 5955), SCAN_SAME_ROUTER);
    CHECK_EQ_INT(flags_for(2412, 2413), 0);
}

static void test_same_block_public(void)
{
    CHECK_EQ_INT(scan_same_block("02:00:00:00:00:23", "06:00:00:00:00:2f"), 1);
    CHECK_EQ_INT(scan_same_block("02:00:00:00:00:2f", "02:00:00:00:00:30"), 0);
    CHECK_EQ_INT(scan_same_block("02:00:00:00:00:23", "02:00:00:00:01:23"), 0);
    CHECK_EQ_INT(scan_same_block("02:00:00:00:00:23", "zz"), 0);
    CHECK_EQ_INT(scan_same_block("", ""), 0);
}

static void test_same_router(void)
{
    static const struct { const char *bssid; uint16_t freq; int want; } cases[] = {
        { "02:00:00:00:00:60", 2462, 1 },   /* the connected AP */
        { "06:00:00:00:00:60", 2462, 1 },   /* a guest on its radio */
        { "02:00:00:00:00:6c", 5765, 1 },   /* the router's 5 GHz radio, same block */
        { "06:00:00:00:00:6c", 5180, 1 },   /* first and last octets differ, other band */
        { "02:00:00:00:00:70", 5765, 0 },   /* the next block: another device */
        { "02:00:00:00:00:61", 2437, 0 },   /* same band, another channel: another device */
        { "02:00:00:11:22:60", 5765, 0 },   /* middle octets differ */
        { "02:00:00:00:00", 5765, 0 },      /* malformed */
    };
    link_info_t link;
    scan_result_t e;

    memset(&link, 0, sizeof(link));
    link.connected = 1;
    link.freq_mhz  = 2462;
    snprintf(link.bssid, sizeof(link.bssid), "02:00:00:00:00:60");
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        memset(&e, 0, sizeof(e));
        snprintf(e.bssid, sizeof(e.bssid), "%s", cases[i].bssid);
        e.freq_mhz = cases[i].freq;
        TEST_RECORD_(scan_is_same_router(&e, &link) == cases[i].want,
                     "case %zu: %s @ %u", i, cases[i].bssid, (unsigned)cases[i].freq);
    }

    /* STATUS and the scan disagree on the channel (it just moved): the
       connected BSSID is still the router, a same-band sibling is not. */
    link.freq_mhz = 5180;
    snprintf(e.bssid, sizeof(e.bssid), "02:00:00:00:00:60");
    e.freq_mhz = 5765;
    CHECK_EQ_INT(scan_is_same_router(&e, &link), 1);
    snprintf(e.bssid, sizeof(e.bssid), "02:00:00:00:00:6c");
    CHECK_EQ_INT(scan_is_same_router(&e, &link), 0);

    link.freq_mhz = 0;                 /* no frequency: no band to compare */
    CHECK_EQ_INT(scan_is_same_router(&e, &link), 0);
    link.freq_mhz = 2462;
    link.connected = 0;
    CHECK_EQ_INT(scan_is_same_router(&e, &link), 0);
}

static void test_connected_bssid(void)
{
    link_info_t link;
    scan_result_t e;

    memset(&link, 0, sizeof(link));
    memset(&e, 0, sizeof(e));
    link.connected = 1;
    snprintf(link.bssid, sizeof(link.bssid), "02:00:00:00:00:0a");
    snprintf(e.bssid, sizeof(e.bssid), "02:00:00:00:00:0A");
    CHECK_EQ_INT(has_flag(&e, &link, SCAN_OWN), 1);
    snprintf(e.bssid, sizeof(e.bssid), "02:00:00:00:00:0b");   /* a sibling isn't it */
    CHECK_EQ_INT(has_flag(&e, &link, SCAN_OWN), 0);
    snprintf(link.bssid, sizeof(link.bssid), "bad");
    snprintf(e.bssid, sizeof(e.bssid), "bad");                 /* equal but not a MAC */
    CHECK_EQ_INT(has_flag(&e, &link, SCAN_OWN), 0);
}

int main(void)
{
    RUN(test_parse_basic);
    RUN(test_parse_empty);
    RUN(test_parse_malformed);
    RUN(test_parse_unknown_freq);
    RUN(test_freq_lookup);
    RUN(test_channel_tables_ascend);
    RUN(test_parse_warns_once_per_unknown_row);
    RUN(test_parse_truncated_4096);
    RUN(test_parse_escaped_and_long_ssid);
    RUN(test_parse_max_results);
    RUN(test_status_completed);
    RUN(test_status_scanning);
    RUN(test_status_fail_clears_everything);
    RUN(test_status_handshake_with_bssid_not_connected);
    RUN(test_status_completed_without_bssid_not_connected);
    RUN(test_status_ssid_with_equals);
    RUN(test_status_long_values_truncate);
    RUN(test_ssid_truncation_drops_partial_escape);
    RUN(test_signal_poll);
    RUN(test_signal_poll_fail_clears_signal);
    RUN(test_signal_poll_bad_numbers);
    RUN(test_same_radio);
    RUN(test_connected_bssid);
    RUN(test_same_router);
    RUN(test_same_block_public);
    RUN(test_router_flags_use_the_physical_band);
    return test_finish();
}
