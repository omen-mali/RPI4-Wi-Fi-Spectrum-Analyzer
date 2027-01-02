/**
 * @file rescore.c
 * @brief wsa_rescore: one cycle through channel_analyzer_analyze(), for scripts/rescore.py.
 *
 * Usage: wsa_rescore <country> < cycle
 *
 * Input, one line each of at most LINE_MAX_LEN - 1 characters, exactly one link line:
 *   link <bssid> <freq>    connected (freq 0 when STATUS gave none), or
 *   link -                 not connected
 *   ap <bssid> <freq> <dbm> <width> <center>    width and centre 0 when unknown
 *
 * Output, per channel in the analyzer's order, then per band, then the 5 GHz pick:
 *   ch <ch> <score_tenths> <rule> <same_radios> <cover_radios> <overlap_radios>
 *      <same_n> <cover_n> <overlap_n> <wide_tenths>         (one line, rule radar,
 *                                                            not_1_6_11 or -, wide - for none)
 *   best <2.4|5> <ch> <score_tenths>                        (- - without a candidate)
 *   pick <width> <assumed 0|1> <radar 0|1> <radar_ch> <radar_tenths>
 *                                                           (- - without a radar pick)
 *
 * Any malformed line, more than MAX_SCAN_RESULTS ap lines or an unknown country prints an
 * error on stderr and nothing on stdout, with exit status 1.
 */

#include "channel_analyzer.h"
#include "regdomain.h"
#include "scan_parse.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LINE_MAX_LEN 128
#define MAX_FIELDS   6

static scan_buffer_t     scan;
static analysis_result_t result;

static int fail(unsigned long line, const char *what)
{
    if (line) {
        fprintf(stderr, "wsa_rescore: line %lu: %s\n", line, what);
    } else {
        fprintf(stderr, "wsa_rescore: %s\n", what);
    }
    return 1;
}

/** @return 1 when @p s is a whole decimal integer in [@p min, @p max]. */
static int parse_int(const char *s, long min, long max, long *out)
{
    char *end;

    errno = 0;
    *out = strtol(s, &end, 10);
    return errno == 0 && end != s && *end == '\0' && *out >= min && *out <= max;
}

static int parse_bssid(const char *s, char *out)
{
    const size_t n = strlen(s);

    if (n == 0 || n >= BSSID_STR_LEN) {
        return 0;
    }
    memcpy(out, s, n + 1);
    return 1;
}

static int parse_link(char **f, size_t n, link_info_t *link)
{
    long freq;

    if (n == 2 && strcmp(f[1], "-") == 0) {
        return 1;
    }
    if (n != 3 || !parse_bssid(f[1], link->bssid) || !parse_int(f[2], 0, 65535, &freq)) {
        return 0;
    }
    link->connected = 1;
    link->freq_mhz  = (uint16_t)freq;
    return 1;
}

static int parse_ap(char **f, size_t n, scan_result_t *e)
{
    long freq, dbm, width, center;

    if (n != 6 || !parse_bssid(f[1], e->bssid) || !parse_int(f[2], 1, 65535, &freq) ||
        !parse_int(f[3], -128, 127, &dbm) || !parse_int(f[4], 0, 65535, &width) ||
        !parse_int(f[5], 0, 65535, &center)) {
        return 0;
    }
    e->freq_mhz       = (uint16_t)freq;
    e->signal_dbm     = (int8_t)dbm;
    e->channel        = scan_freq_to_channel(e->freq_mhz);
    e->band           = scan_freq_to_band(e->freq_mhz);
    e->ies.width_mhz  = (uint16_t)width;
    e->ies.center_mhz = (uint16_t)center;
    return 1;
}

/**
 * @brief Read one line into @p buf, without its newline (the last line may have none).
 *
 * @return 1 for a line, 0 at the input's end, -1 for a line too long or holding a NUL byte.
 */
static int read_line(FILE *in, char *buf, size_t size)
{
    size_t n = 0;
    int    c;

    while ((c = getc(in)) != EOF && c != '\n') {
        if (c == '\0' || n + 1 == size) {
            return -1;
        }
        buf[n++] = (char)c;
    }
    buf[n] = '\0';
    return c != EOF || n > 0;
}

static int read_cycle(FILE *in)
{
    char          buf[LINE_MAX_LEN];
    unsigned long line = 0;
    int           links = 0;
    int           got;

    while ((got = read_line(in, buf, sizeof(buf))) != 0) {
        char  *f[MAX_FIELDS + 1];
        char  *save = NULL;
        size_t n = 0;

        line++;
        if (got < 0) {
            return fail(line, "line too long or holding a NUL byte");
        }
        for (char *t = strtok_r(buf, " ", &save); t && n <= MAX_FIELDS;
             t = strtok_r(NULL, " ", &save)) {
            f[n++] = t;
        }
        if (n == 0 || n > MAX_FIELDS) {
            return fail(line, n == 0 ? "empty line" : "too many fields");
        }
        if (strcmp(f[0], "link") == 0) {
            if (links++ || !parse_link(f, n, &scan.link)) {
                return fail(line, links > 1 ? "second link line"
                                            : "want link <bssid> <freq> or link -");
            }
        } else if (strcmp(f[0], "ap") == 0) {
            if (scan.count == MAX_SCAN_RESULTS) {
                return fail(line, "more ap lines than MAX_SCAN_RESULTS");
            }
            if (!parse_ap(f, n, &scan.entries[scan.count++])) {
                return fail(line, "want ap <bssid> <freq> <dbm> <width> <center>");
            }
        } else {
            return fail(line, "unknown line kind");
        }
    }
    if (ferror(in)) {
        return fail(0, "can't read stdin");
    }
    return links == 1 ? 0 : fail(0, "no link line");
}

static const char *rule_name(uint8_t rule)
{
    switch (rule) {
    case PICK_RULE_RADAR:
        return "radar";
    case PICK_RULE_NOT_1_6_11:
        return "not_1_6_11";
    default:
        return "-";
    }
}

static void print_best(const char *band, uint8_t ch, int32_t tenths)
{
    if (ch == 0) {
        printf("best %s - -\n", band);
    } else {
        printf("best %s %u %ld\n", band, (unsigned)ch, (long)tenths);
    }
}

int main(int argc, char **argv)
{
    const regdomain_t *rd;
    int                exact;

    if (argc != 2) {
        return fail(0, "usage: wsa_rescore <country> < cycle");
    }
    rd = regdomain_lookup(argv[1], &exact);
    if (!exact) {
        fprintf(stderr, "wsa_rescore: unknown country '%s'\n", argv[1]);
        return 1;
    }
    if (read_cycle(stdin) != 0) {
        return 1;
    }
    channel_analyzer_analyze(rd, &scan, &result);
    for (size_t i = 0; i < result.channel_count; i++) {
        const channel_metric_t *m = &result.channels[i];

        printf("ch %u %ld %s %u %u %u %lu %lu %lu ", (unsigned)m->channel_number,
               (long)m->score_tenths, rule_name(m->pick_rule), (unsigned)m->same_radios,
               (unsigned)m->cover_radios, (unsigned)m->overlap_radios,
               (unsigned long)m->same_n, (unsigned long)m->cover_n, (unsigned long)m->overlap_n);
        if (m->wide_tenths == WIDE_NONE) {
            printf("-\n");
        } else {
            printf("%ld\n", (long)m->wide_tenths);
        }
    }
    print_best("2.4", result.best_channel_2_4ghz, result.best_tenths_2_4ghz);
    print_best("5", result.best_channel_5ghz, result.best_tenths_5ghz);
    printf("pick %u %u %u ", (unsigned)result.width_5ghz, (unsigned)result.width_5ghz_assumed,
           (unsigned)result.radar_5ghz);
    if (result.radar_channel_5ghz == 0) {
        printf("- -\n");
    } else {
        printf("%u %ld\n", (unsigned)result.radar_channel_5ghz, (long)result.radar_tenths_5ghz);
    }
    return fflush(stdout) == 0 ? 0 : fail(0, "can't write stdout");
}
