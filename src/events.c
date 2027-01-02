/**
 * @file events.c
 * @brief JSON event lines for -j, in the format of docs/JSON-OUTPUT.md.
 *
 * Runs on the scanner and analyzer threads: no allocation, and lines go out
 * through the logger's ring.
 */

#include "events.h"
#include "logger.h"
#include "scan_parse.h"
#include "score_model.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/* Room for a fully escaped SSID (6 bytes per byte) plus quotes. */
#define JSON_STR_MAX  (6 * MAX_SSID_LEN + 3)

size_t events_json_escape(char *dst, size_t dst_size, const char *src)
{
    static const char hex[] = "0123456789abcdef";
    size_t n = 0;

    if (dst_size == 0) {
        return 0;
    }
    for (; *src; src++) {
        unsigned char c = (unsigned char)*src;
        char          esc[7];
        size_t        len;

        if (c == '"' || c == '\\') {
            esc[0] = '\\';
            esc[1] = (char)c;
            len = 2;
        } else if (c < 0x20 || c >= 0x7f) {
            esc[0] = '\\';
            esc[1] = 'u';
            esc[2] = '0';
            esc[3] = '0';
            esc[4] = hex[c >> 4];
            esc[5] = hex[c & 0xf];
            len = 6;
        } else {
            esc[0] = (char)c;
            len = 1;
        }
        if (n + len > dst_size - 1) {
            break;
        }
        memcpy(dst + n, esc, len);
        n += len;
    }
    dst[n] = '\0';
    return n;
}

/** @p s as a quoted JSON string, or null when @p s is NULL. */
static const char *json_str(char *buf, const char *s)
{
    size_t n;

    if (!s) {
        return "null";
    }
    buf[0] = '"';
    n = events_json_escape(buf + 1, JSON_STR_MAX - 2, s);
    buf[n + 1] = '"';
    buf[n + 2] = '\0';
    return buf;
}

static const char *json_int(char *buf, size_t size, int valid, long v)
{
    if (!valid) {
        return "null";
    }
    snprintf(buf, size, "%ld", v);
    return buf;
}

static const char *json_bool(int b)
{
    return b ? "true" : "false";
}

/* An unknown band is labelled by side of 5000 MHz: the schema has only the two values. */
static const char *band_name(wifi_band_t band, uint16_t freq_mhz)
{
    if (band == BAND_UNKNOWN) {
        return scan_freq_is_5ghz_side(freq_mhz) ? "5" : "2.4";
    }
    return band == BAND_2_4_GHZ ? "2.4" : "5";
}

/* fmt supplies the leading comma and the closing brace. */
static void emit(const char *type, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));

static void emit(const char *type, const char *fmt, ...)
{
    char    line[LOG_LINE_MAX];
    va_list args;
    int     head;
    int     body;

    head = snprintf(line, sizeof(line), "{\"schema\":%d,\"type\":\"%s\"",
                    EVENTS_SCHEMA, type);
    if (head < 0 || (size_t)head >= sizeof(line)) {
        return;
    }
    va_start(args, fmt);
    body = vsnprintf(line + head, sizeof(line) - (size_t)head, fmt, args);
    va_end(args);
    if (body < 0) {
        return;
    }
    /* Too long: the logger drops and counts it on length alone. */
    logger_emit_event(line, (size_t)head + (size_t)body);
}

void events_start(const char *iface, const char *country,
                  const char *radio_country, uint32_t period_ms,
                  uint32_t wake_tolerance_ns)
{
    char ifs[JSON_STR_MAX], cs[JSON_STR_MAX], rcs[JSON_STR_MAX];

    if (!logger_events_enabled()) {
        return;
    }
    emit("start", ",\"version\":\"%s\",\"iface\":%s,\"country\":%s,"
         "\"radio_country\":%s,\"period_ms\":%u,\"wake_tolerance_ns\":%u,"
         "\"score_model\":%d,\"overlap_factor\":%g,\"half_load\":%g}",
         APP_VERSION, json_str(ifs, iface), json_str(cs, country),
         json_str(rcs, radio_country), period_ms, wake_tolerance_ns, SCORE_MODEL,
         SCORE_OVERLAP_FACTOR, SCORE_HALF_LOAD);
}

/** @return How many entries are on the connected AP's router (left out of scoring). */
static size_t emit_aps(const scan_buffer_t *scan, unsigned long long cycle)
{
    char   bs[JSON_STR_MAX], ss[JSON_STR_MAX];
    char   width[8], center[8], stations[8], util[8];
    size_t excluded = 0;

    for (size_t i = 0; i < scan->count; i++) {
        const scan_result_t *e = &scan->entries[i];
        unsigned f = scan_router_flags(e, &scan->link);
        int own = (f & SCAN_OWN) != 0;
        int same_radio = (f & SCAN_SAME_RADIO) != 0;
        int same_router = (f & SCAN_SAME_ROUTER) != 0;
        int has_width = e->ies.width_mhz != 0 && e->ies.center_mhz != 0;

        excluded += (size_t)same_router;
        emit("ap", ",\"cycle\":%llu,\"bssid\":%s,\"ssid\":%s,\"freq\":%u,"
             "\"ch\":%u,\"band\":\"%s\",\"dbm\":%d,\"own\":%s,\"same_radio\":%s,"
             "\"same_router\":%s,\"width\":%s,\"center\":%s,\"stations\":%s,"
             "\"utilization\":%s}",
             cycle, json_str(bs, e->bssid), json_str(ss, e->ssid),
             (unsigned)e->freq_mhz, (unsigned)e->channel, band_name(e->band, e->freq_mhz),
             (int)e->signal_dbm, json_bool(own), json_bool(same_radio),
             json_bool(same_router),
             json_int(width, sizeof(width), has_width, (long)e->ies.width_mhz),
             json_int(center, sizeof(center), has_width, (long)e->ies.center_mhz),
             json_int(stations, sizeof(stations), e->ies.has_load, (long)e->ies.stations),
             json_int(util, sizeof(util), e->ies.has_load, (long)e->ies.utilization_pct));
    }
    return excluded;
}

static void emit_link(const link_info_t *l, unsigned long long cycle)
{
    char st[JSON_STR_MAX], bs[JSON_STR_MAX], ss[JSON_STR_MAX];
    char freq[8], rssi[8], speed[8];
    int  signal = l->connected && l->has_signal;

    emit("link", ",\"cycle\":%llu,\"connected\":%s,\"wpa_state\":%s,"
         "\"bssid\":%s,\"ssid\":%s,\"freq\":%s,\"rssi\":%s,\"linkspeed\":%s}",
         cycle, json_bool(l->connected), json_str(st, l->wpa_state),
         json_str(bs, l->connected ? l->bssid : NULL),
         json_str(ss, l->connected ? l->ssid : NULL),
         json_int(freq, sizeof(freq), l->connected && l->freq_mhz != 0, l->freq_mhz),
         json_int(rssi, sizeof(rssi), signal, l->rssi_dbm),
         json_int(speed, sizeof(speed), signal, l->linkspeed_mbps));
}

/** A score in tenths as N.N. Formatting the float could round half-way values differently. */
static const char *tenths_str(char *buf, size_t size, int32_t tenths)
{
    const uint32_t mag = tenths < 0 ? 0u - (uint32_t)tenths : (uint32_t)tenths;

    snprintf(buf, size, "%s%u.%u", tenths < 0 ? "-" : "", (unsigned)(mag / 10u),
             (unsigned)(mag % 10u));
    return buf;
}

/** A load numerator over SCORE_SPAN, rounded to four decimals: n / 30 is never half-way. */
static const char *load_str(char *buf, size_t size, uint32_t n)
{
    const uint64_t t = ((uint64_t)n * 10000u + SCORE_SPAN / 2) / SCORE_SPAN;

    snprintf(buf, size, "%llu.%04u", (unsigned long long)(t / 10000u),
             (unsigned)(t % 10000u));
    return buf;
}

static const char *pick_rule_json(uint8_t rule)
{
    switch (rule) {
    case PICK_RULE_RADAR:
        return "\"radar\"";
    case PICK_RULE_NOT_1_6_11:
        return "\"not_1_6_11\"";
    default:
        return "null";
    }
}

static void emit_channels(const analysis_result_t *r, unsigned long long cycle)
{
    for (size_t i = 0; i < r->channel_count; i++) {
        const channel_metric_t *m = &r->channels[i];
        char avg[8], max[8], score[16], wide[16];
        char same[24], cover[24], overlap[24];

        emit("channel", ",\"cycle\":%llu,\"ch\":%u,\"freq\":%u,\"band\":\"%s\","
             "\"aps\":%u,\"avg_dbm\":%s,\"max_dbm\":%s,\"score\":%s,\"pick_rule\":%s,"
             "\"same_radios\":%u,\"cover_radios\":%u,"
             "\"overlap_radios\":%u,\"same_load\":%s,\"cover_load\":%s,"
             "\"overlap_load\":%s,\"wide_score\":%s}",
             cycle, (unsigned)m->channel_number, (unsigned)m->freq_mhz,
             band_name(m->band, m->freq_mhz), (unsigned)m->ap_count,
             json_int(avg, sizeof(avg), m->ap_count > 0, m->avg_signal_dbm),
             json_int(max, sizeof(max), m->ap_count > 0, m->max_signal_dbm),
             tenths_str(score, sizeof(score), m->score_tenths),
             pick_rule_json(m->pick_rule),
             (unsigned)m->same_radios, (unsigned)m->cover_radios,
             (unsigned)m->overlap_radios, load_str(same, sizeof(same), m->same_n),
             load_str(cover, sizeof(cover), m->cover_n),
             load_str(overlap, sizeof(overlap), m->overlap_n),
             m->wide_tenths == WIDE_NONE ? "null" : tenths_str(wide, sizeof(wide), m->wide_tenths));
    }
}

/** A best score, or null for channel 0 (no candidate). */
static const char *best_score(char *buf, size_t size, uint8_t ch, int32_t tenths)
{
    return ch == 0 ? "null" : tenths_str(buf, size, tenths);
}

static void emit_analysis(const scan_buffer_t *scan, const analysis_result_t *r,
                          unsigned long long cycle, size_t excluded)
{
    char c24[8], s24[32], c5[8], s5[32], bs[JSON_STR_MAX], cr[8], sr[32];

    emit("analysis", ",\"cycle\":%llu,\"best_24_ch\":%s,\"best_24_score\":%s,"
         "\"best_5_ch\":%s,\"best_5_score\":%s,\"excluded_bssid\":%s,"
         "\"excluded_aps\":%zu,\"width_5\":%u,\"width_5_assumed\":%s,\"radar_5\":%s,"
         "\"best_5_radar_ch\":%s,\"best_5_radar_score\":%s}",
         cycle,
         json_int(c24, sizeof(c24), r->best_channel_2_4ghz != 0, r->best_channel_2_4ghz),
         best_score(s24, sizeof(s24), r->best_channel_2_4ghz, r->best_tenths_2_4ghz),
         json_int(c5, sizeof(c5), r->best_channel_5ghz != 0, r->best_channel_5ghz),
         best_score(s5, sizeof(s5), r->best_channel_5ghz, r->best_tenths_5ghz),
         json_str(bs, scan->link.connected ? scan->link.bssid : NULL), excluded,
         (unsigned)r->width_5ghz, json_bool(r->width_5ghz_assumed), json_bool(r->radar_5ghz),
         json_int(cr, sizeof(cr), r->radar_channel_5ghz != 0, r->radar_channel_5ghz),
         best_score(sr, sizeof(sr), r->radar_channel_5ghz, r->radar_tenths_5ghz));
}

static void emit_overrun(uint32_t skipped, uint64_t total)
{
    if (skipped > 0) {
        emit("overrun", ",\"skipped\":%u,\"total\":%llu}", skipped,
             (unsigned long long)total);
    }
}

void events_cycle(const scan_buffer_t *scan, uint32_t skipped,
                  const analysis_result_t *result)
{
    unsigned long long cycle = (unsigned long long)scan->cycle;

    if (!logger_events_enabled()) {
        return;
    }
    emit_overrun(skipped, scan->overruns);
    emit("scan", ",\"cycle\":%llu,\"mono_ms\":%llu,\"scan_ms\":%u,"
         "\"ap_count\":%zu,\"truncated\":%s}",
         cycle, (unsigned long long)(scan->timestamp_ns / 1000000ULL),
         scan->scan_ms, scan->count, json_bool(scan->truncated));
    size_t excluded = emit_aps(scan, cycle);

    emit_link(&scan->link, cycle);
    emit_channels(result, cycle);
    emit_analysis(scan, result, cycle, excluded);
}

void events_shutdown(int exit_code)
{
    if (!logger_events_enabled()) {
        return;
    }
    emit("shutdown", ",\"exit_code\":%d}", exit_code);
}

void events_scan_failed(const scan_buffer_t *scan, uint32_t skipped)
{
    char rs[JSON_STR_MAX];

    if (!logger_events_enabled()) {
        return;
    }
    emit_overrun(skipped, scan->overruns);
    emit("scan_failed", ",\"cycle\":%llu,\"reason\":%s}",
         (unsigned long long)scan->cycle, json_str(rs, scan->failure ? scan->failure : ""));
}
