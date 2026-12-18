/**
 * @file test_ap_ies.c
 * @brief Element parsing (ap_ies.c), on synthetic element bytes.
 */

#include "ap_ies.h"
#include "test.h"

#include <stdio.h>
#include <string.h>

#define SSID_IE "0003616263"                /* SSID "abc" */
#define PAD_18  "000000000000000000000000000000000000"
#define PAD_20  "0000000000000000000000000000000000000000"
/* HT Operation, 22 bytes: primary channel, then the given byte 1 */
#define HT(ch, b1) "3d16" ch b1 PAD_20
#define HT_CCFS2(b1, b2, b3) "3d16" "24" b1 b2 b3 PAD_18
#define VHT(w, c0, c1) "c003" w c0 c1
#define HE_VHT(w, c0, c1) "ff0a" "24" "004000" "00" "0000" w c0 c1
#define LOAD   "0b05" "0300" "80" "0000"

/* Nonzero bytes expose fields the parser fails to clear. */
static int parse(const char *ies, uint16_t primary, ap_ies_t *o)
{
    char hex[512];
    snprintf(hex, sizeof(hex), "%s%s", SSID_IE, ies);
    memset(o, 0xA5, sizeof(*o));
    return ap_ies_parse(hex, strlen(hex), primary, o);
}

static void check_width(const char *ies, uint16_t primary, unsigned w, unsigned c)
{
    ap_ies_t o;

    CHECK_EQ_INT(parse(ies, primary, &o), 0);
    CHECK_EQ_INT(o.width_mhz, w);
    CHECK_EQ_INT(o.center_mhz, c);
}

static void test_ie_ht40_above_24(void)  { check_width(HT("01", "05"), 2412, 40, 2422); }
static void test_ie_ht40_below_24(void)  { check_width(HT("0b", "07"), 2462, 40, 2452); }
static void test_ie_ht_offset_without_sta_width(void) { check_width(HT("01", "01"), 2412, 20, 2412); }
static void test_ie_no_ht_is_20(void)    { check_width("", 2437, 20, 2437); }

static void test_ie_vht80(void)  { check_width(VHT("01", "2a", "00"), 5220, 80, 5210); }
static void test_ie_vht160(void) { check_width(VHT("01", "2a", "32"), 5180, 160, 5250); }

static void test_ie_vht160_via_ht_ccfs2(void)
{
    check_width(HT_CCFS2("05", "40", "06") VHT("01", "2a", "00"), 5180, 160, 5250);
}

static void test_ie_vht80p80_reports_primary_segment(void)
{
    check_width(VHT("01", "2a", "9b"), 5220, 80, 5210);
}

static void test_ie_vht_segments_4_apart(void)
{
    check_width(VHT("01", "2a", "2e"), 5220, 0, 0);
}

static void test_ie_vht_on_24_ignored(void)
{
    check_width(HT("01", "05") VHT("01", "2a", "00"), 2412, 40, 2422);
}

static void test_ie_he_vht_info_without_vht(void)
{
    /* ext 36, parameters with bit 14, colour, MCS set, VHT info */
    check_width("ff0a" "24" "004000" "00" "0000" "012a00", 5220, 80, 5210);
}

static void test_ie_center_missing_primary(void)
{
    check_width(VHT("01", "3a", "00"), 5180, 0, 0);
}

static void test_ie_vht80_centred_on_primary(void)
{
    check_width(VHT("01", "2c", "00"), 5220, 0, 0);
}

static void test_ie_ht40_above_channel_64(void) { check_width(HT("40", "05"), 5320, 0, 0); }
static void test_ie_ht40_below_on_channel_1(void) { check_width(HT("01", "07"), 2412, 0, 0); }
static void test_ie_ht40_5ghz(void)      { check_width(HT("24", "05"), 5180, 40, 5190); }

static void test_ie_vht_width0_defers_to_ht(void)
{
    check_width(HT("24", "05") VHT("00", "2a", "00"), 5180, 40, 5190);
}

static void test_ie_short_vht_ignored(void)
{
    check_width("c002" "012a" HT("24", "05"), 5180, 40, 5190);
}

static void test_ie_first_element_wins(void)
{
    ap_ies_t o;

    check_width(HT("01", "05") HT("01", "01"), 2412, 40, 2422);
    check_width(VHT("01", "2a", "00") VHT("03", "3a", "00"), 5220, 80, 5210);
    CHECK_EQ_INT(parse(LOAD "0b05" "0900" "ff" "0000", 2412, &o), 0);
    CHECK_EQ_INT(o.stations, 3);
    CHECK_EQ_INT(o.utilization_pct, 50);
}

static void test_ie_he_without_vht_info_bit(void)
{
    check_width("ff0a" "24" "000000" "00" "0000" "012a00", 5220, 20, 5220);
}

static void test_ie_ht_primary_mismatch(void)
{
    check_width(HT("06", "05"), 2412, 0, 0);
    check_width(HT("06", "05"), 2437, 40, 2447);
}

static void test_ie_vht_legacy_widths(void)
{
    check_width(VHT("02", "32", "00"), 5180, 160, 5250);
    check_width(VHT("03", "2a", "9b"), 5220, 80, 5210);
    check_width(VHT("04", "2a", "00"), 5220, 0, 0);
}

static void test_ie_vht_beats_he(void)
{
    check_width(VHT("01", "2a", "00") HE_VHT("01", "2a", "32"), 5180, 80, 5210);
    check_width(HE_VHT("01", "2a", "32") VHT("01", "2a", "00"), 5180, 80, 5210);
    check_width(HE_VHT("01", "2a", "32"), 5180, 160, 5250);
}

static void test_ie_vht_full_length(void)
{
    ap_ies_t o;

    CHECK_EQ_INT(parse("c005" "012a00" "0000" LOAD, 5220, &o), 0);
    CHECK_EQ_INT(o.width_mhz, 80);
    CHECK_EQ_INT(o.center_mhz, 5210);
    CHECK_EQ_INT(o.stations, 3);
}

static void test_ie_short_ht(void)       { check_width("3d0101", 2412, 0, 0); }

static void test_ie_empty(void)
{
    ap_ies_t o;

    memset(&o, 0xA5, sizeof(o));
    CHECK_EQ_INT(ap_ies_parse("", 0, 2412, &o), -1);
    CHECK_EQ_INT(o.width_mhz, 0);
    CHECK_EQ_INT(o.has_load, 0);
}

static void test_ie_bad_hex(void)
{
    ap_ies_t o;
    const char *odd = "0003616263" "0";
    const char *bad = "0003zz62" "63";

    memset(&o, 0xA5, sizeof(o));
    CHECK_EQ_INT(ap_ies_parse(odd, strlen(odd), 2412, &o), -1);
    CHECK_EQ_INT(o.width_mhz + o.center_mhz + o.stations, 0);
    memset(&o, 0xA5, sizeof(o));
    CHECK_EQ_INT(ap_ies_parse(bad, strlen(bad), 2412, &o), -1);
    CHECK_EQ_INT(o.width_mhz + o.center_mhz + o.stations, 0);
}

static void test_ie_cut_element(void)
{
    ap_ies_t o;

    memset(&o, 0xA5, sizeof(o));
    CHECK_EQ_INT(parse("0b05" "0300", 2412, &o), -1);
    CHECK_EQ_INT(o.width_mhz + o.center_mhz + o.stations + o.has_load, 0);
    CHECK_EQ_INT(parse("0b", 2412, &o), -1);
    CHECK_EQ_INT(o.width_mhz + o.center_mhz + o.stations + o.has_load, 0);
}

static void test_ie_load(void)
{
    ap_ies_t o;

    CHECK_EQ_INT(parse(LOAD, 2412, &o), 0);
    CHECK_EQ_INT(o.has_load, 1);
    CHECK_EQ_INT(o.stations, 3);
    CHECK_EQ_INT(o.utilization_pct, 50);
}

static void test_ie_load_bounds(void)
{
    ap_ies_t o;

    CHECK_EQ_INT(parse("0b050201020000", 2412, &o), 0);
    CHECK_EQ_INT(o.stations, 258);
    CHECK_EQ_INT(o.utilization_pct, 1);
    CHECK_EQ_INT(parse("0b050000000000", 2412, &o), 0);
    CHECK_EQ_INT(o.has_load, 1);
    CHECK_EQ_INT(o.stations, 0);

    CHECK_EQ_INT(parse("0b05" "0000" "00" "0000", 2412, &o), 0);
    CHECK_EQ_INT(o.utilization_pct, 0);
    CHECK_EQ_INT(parse("0b05" "0100" "ff" "0000", 2412, &o), 0);
    CHECK_EQ_INT(o.utilization_pct, 100);
}

static void test_ie_no_load(void)
{
    ap_ies_t o;

    CHECK_EQ_INT(parse(HT("01", "05"), 2412, &o), 0);
    CHECK_EQ_INT(o.has_load, 0);
    CHECK_EQ_INT(o.stations, 0);
    CHECK_EQ_INT(o.utilization_pct, 0);
}

static void test_ie_short_load(void)
{
    ap_ies_t o;

    CHECK_EQ_INT(parse("0b03" "0300" "80", 2412, &o), 0);
    CHECK_EQ_INT(o.has_load, 0);
    CHECK_EQ_INT(o.width_mhz, 20);
}

static void test_ie_bad_width_keeps_load(void)
{
    ap_ies_t o;

    CHECK_EQ_INT(parse(VHT("01", "3a", "00") LOAD, 5180, &o), 0);
    CHECK_EQ_INT(o.width_mhz, 0);
    CHECK_EQ_INT(o.has_load, 1);
    CHECK_EQ_INT(o.stations, 3);
}

/* The parser modifies its input. */
static int reply(const char *text, const char *bssid, ap_ies_t *o)
{
    char buf[1024];

    snprintf(buf, sizeof(buf), "%s", text);
    memset(o, 0xA5, sizeof(*o));
    return ap_ies_from_bss_reply(buf, bssid, 5220, o);
}

static void test_bss_reply_parses(void)
{
    ap_ies_t o;

    CHECK_EQ_INT(reply("bssid=02:00:00:00:00:0a\nie=" VHT("01", "2a", "00") LOAD "\n",
                       "02:00:00:00:00:0A", &o), 0);
    CHECK_EQ_INT(o.width_mhz, 80);
    CHECK_EQ_INT(o.stations, 3);
}

static void test_bss_reply_other_bssid(void)
{
    ap_ies_t o;

    CHECK_EQ_INT(reply("bssid=02:00:00:00:00:02\nie=" LOAD "\n", "02:00:00:00:00:01", &o), -1);
    CHECK_EQ_INT(o.has_load + o.stations + o.width_mhz, 0);
}

static void test_bss_reply_no_ie(void)
{
    ap_ies_t o;

    CHECK_EQ_INT(reply("bssid=02:00:00:00:00:01\n", "02:00:00:00:00:01", &o), -1);
    CHECK_EQ_INT(o.has_load + o.stations + o.width_mhz, 0);
}

static void test_bss_reply_no_bssid(void)
{
    ap_ies_t o;

    CHECK_EQ_INT(reply("ie=" LOAD "\n", "02:00:00:00:00:01", &o), -1);
    CHECK_EQ_INT(o.has_load + o.stations + o.width_mhz + o.utilization_pct, 0);
}

static void test_bss_reply_blank_ie(void)
{
    ap_ies_t o;

    CHECK_EQ_INT(reply("bssid=02:00:00:00:00:01\nie=\n", "02:00:00:00:00:01", &o), -1);
    CHECK_EQ_INT(o.has_load + o.stations + o.width_mhz, 0);
}

static void test_bss_reply_empty(void)
{
    ap_ies_t o;

    CHECK_EQ_INT(reply("", "02:00:00:00:00:01", &o), -1);
    CHECK_EQ_INT(o.has_load + o.stations + o.width_mhz, 0);
}

int main(void)
{
    RUN(test_ie_ht40_above_24);
    RUN(test_ie_ht40_below_24);
    RUN(test_ie_ht_offset_without_sta_width);
    RUN(test_ie_no_ht_is_20);
    RUN(test_ie_vht80);
    RUN(test_ie_vht160);
    RUN(test_ie_vht160_via_ht_ccfs2);
    RUN(test_ie_vht80p80_reports_primary_segment);
    RUN(test_ie_vht_segments_4_apart);
    RUN(test_ie_vht_on_24_ignored);
    RUN(test_ie_he_vht_info_without_vht);
    RUN(test_ie_center_missing_primary);
    RUN(test_ie_vht80_centred_on_primary);
    RUN(test_ie_ht40_above_channel_64);
    RUN(test_ie_ht40_below_on_channel_1);
    RUN(test_ie_ht40_5ghz);
    RUN(test_ie_vht_width0_defers_to_ht);
    RUN(test_ie_short_vht_ignored);
    RUN(test_ie_first_element_wins);
    RUN(test_ie_he_without_vht_info_bit);
    RUN(test_ie_ht_primary_mismatch);
    RUN(test_ie_vht_legacy_widths);
    RUN(test_ie_vht_beats_he);
    RUN(test_ie_vht_full_length);
    RUN(test_ie_short_ht);
    RUN(test_ie_empty);
    RUN(test_ie_bad_hex);
    RUN(test_ie_cut_element);
    RUN(test_ie_load);
    RUN(test_ie_load_bounds);
    RUN(test_ie_no_load);
    RUN(test_ie_short_load);
    RUN(test_ie_bad_width_keeps_load);
    RUN(test_bss_reply_parses);
    RUN(test_bss_reply_other_bssid);
    RUN(test_bss_reply_no_ie);
    RUN(test_bss_reply_no_bssid);
    RUN(test_bss_reply_blank_ie);
    RUN(test_bss_reply_empty);
    return test_finish();
}
