/**
 * @file test_scanner.c
 * @brief The scanner's cycle against the fake libwpactrl (wifi_scanner.c).
 *
 * Built with SCAN_COMPLETE_TIMEOUT_MS=300 (see tests/CMakeLists.txt). Each
 * test scripts the fake, runs wifi_scanner_run() in a thread with a 1000 ms
 * period, waits for the effect, stops the thread as main.c does
 * (pthread_cancel + join) and then checks the shared buffer and the log.
 */

#include "fake_wpa_ctrl.h"
#include "log_capture.h"
#include "schedule.h"
#include "test.h"
#include "width_cache.h"
#include "wifi_scanner.h"

#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#define CTRL_PATH "/fake/wpa_supplicant/bcm0"

typedef struct {
    scan_buffer_t    buf;
    pthread_mutex_t  mutex;
    pthread_cond_t   cond;
    wifi_scanner_t  *scanner;
    pthread_t        thread;
    int              started;
} rig_t;

static rig_t rig;

/** Set @p t to @p ms from now on CLOCK_REALTIME (for pthread_cond_timedwait). */
static void deadline_in(struct timespec *t, int ms)
{
    clock_gettime(CLOCK_REALTIME, t);
    ts_add_ms(t, (uint32_t)ms);
}

static void rig_run(void)
{
    rig.started = pthread_create(&rig.thread, NULL, wifi_scanner_run,
                                 rig.scanner) == 0;
}

static int rig_start(int run)
{
    memset(&rig, 0, sizeof(rig));
    /* Junk, so a field the scanner never writes can't pass as zero. */
    memset(&rig.buf.link, 0xA5, sizeof(rig.buf.link));
    rig.buf.cycle     = UINT64_MAX;
    rig.buf.scan_ms   = UINT32_MAX;
    rig.buf.truncated = -1;
    rig.buf.overruns  = UINT64_MAX;
    rig.buf.failure   = "junk";
    pthread_mutex_init(&rig.mutex, NULL);
    pthread_cond_init(&rig.cond, NULL);
    rig.scanner = wifi_scanner_init(CTRL_PATH, 1000, &rig.buf, &rig.mutex, &rig.cond);
    if (!rig.scanner) {
        return -1;
    }
    if (run) {
        rig_run();
    }
    return 0;
}

/** @p after is the previous publish's timestamp_ns (0: none). @p out may be NULL. */
static int wait_next_publish(uint64_t after, int ms, scan_buffer_t *out)
{
    struct timespec t;
    int rc = 0;
    deadline_in(&t, ms);
    pthread_mutex_lock(&rig.mutex);
    while (rig.buf.timestamp_ns <= after && rc == 0) {
        rc = pthread_cond_timedwait(&rig.cond, &rig.mutex, &t);
    }
    int published = rig.buf.timestamp_ns > after;
    if (out) {
        *out = rig.buf;
    }
    pthread_mutex_unlock(&rig.mutex);
    return published ? 0 : -1;
}

static int wait_publish(int ms)
{
    return wait_next_publish(0, ms, NULL);
}

/** As wait_next_publish(), but skip publishes whose failure isn't @p failed. */
static int wait_publish_of(int failed, uint64_t after, int ms, scan_buffer_t *out)
{
    for (int tries = 0; tries < 10; tries++) {
        if (wait_next_publish(after, ms, out) != 0) {
            return -1;
        }
        if ((out->failure != NULL) == failed) {
            return 0;
        }
        after = out->timestamp_ns;
    }
    return -1;
}

static void rig_stop(void);

/** Copy the first publish to @p out, and check it's slot 0's failure, published once. */
static void first_failure(scan_buffer_t *out, int ms)
{
    scan_buffer_t again;

    CHECK_EQ_INT(rig_start(1), 0);
    CHECK_EQ_INT(wait_next_publish(0, ms, out), 0);
    CHECK_EQ_INT(wait_next_publish(out->timestamp_ns, 500, &again), -1);
    rig_stop();
    CHECK(out->failure != NULL);
    CHECK_EQ_INT(out->cycle, 0);
    CHECK_EQ_INT(out->count, 0);
    CHECK_EQ_INT(out->scan_ms, 0);
    CHECK_EQ_INT(out->truncated, 0);
    CHECK_EQ_INT(out->link.connected, 0);
}

static uint64_t mono_ns(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * 1000000000ULL + (uint64_t)now.tv_nsec;
}

/** Number of results the scanner has published into the rig's buffer. */
static size_t published_count(void)
{
    pthread_mutex_lock(&rig.mutex);
    size_t n = rig.buf.count;
    pthread_mutex_unlock(&rig.mutex);
    return n;
}

/** Stop the thread as main.c does (cancel, join), then shut the scanner down. */
static void rig_stop(void)
{
    if (rig.started) {
        pthread_cancel(rig.thread);
        pthread_join(rig.thread, NULL);
        rig.started = 0;
    }
    wifi_scanner_shutdown(rig.scanner);
    rig.scanner = NULL;
    pthread_cond_destroy(&rig.cond);
    pthread_mutex_destroy(&rig.mutex);
}

/** Reset the fake with a working SCAN and the basic fixture as results. */
static void script_ok(void)
{
    fake_wpa_reset();
    fake_wpa_set_reply("SCAN", 0, "OK\n");
    fake_wpa_set_reply_file("SCAN_RESULTS", "basic.txt");
}

static void test_cycle_publishes(void)
{
    script_ok();
    log_capture_begin();
    CHECK_EQ_INT(rig_start(1), 0);
    CHECK_EQ_INT(wait_publish(2000), 0);
    CHECK_EQ_INT(published_count(), 8);
    rig_stop();
    const char *log = log_capture_end();
    CHECK(rig.buf.failure == NULL);
    CHECK(log_contains(log, "Scan complete: 8 APs found"));
    CHECK_EQ_INT(fake_wpa_open_count(), 0);   /* shutdown closed both */
}

static void test_fail_busy_still_reads_results(void)
{
    script_ok();
    fake_wpa_set_reply("SCAN", 0, "FAIL-BUSY\n");
    log_capture_begin();
    CHECK_EQ_INT(rig_start(1), 0);
    CHECK_EQ_INT(wait_publish(2000), 0);
    CHECK_EQ_INT(published_count(), 8);
    rig_stop();
    (void)log_capture_end();
}

static void test_scan_failed_event(void)
{
    script_ok();
    fake_wpa_set_scan_event("<3>CTRL-EVENT-SCAN-FAILED ret=-16");
    log_capture_begin();
    scan_buffer_t snap;
    first_failure(&snap, 1500);
    const char *log = log_capture_end();
    CHECK_STR(snap.failure, "scan failed in the driver");
    CHECK_EQ_INT(snap.count, 0);
    CHECK_EQ_INT(snap.cycle, 0);
    CHECK(log_contains(log, "Scan failed at driver/firmware level"));
    CHECK_EQ_INT(fake_wpa_call_count("SCAN_RESULTS"), 0);
}

static void test_scan_event_timeout(void)
{
    script_ok();
    fake_wpa_set_scan_event(NULL);
    log_capture_begin();
    scan_buffer_t snap;
    first_failure(&snap, 800);
    const char *log = log_capture_end();
    CHECK_STR(snap.failure, "no scan results event");
    CHECK(log_contains(log, "Timed out waiting for scan completion (300 ms)"));
}

static void test_scan_request_errors(void)
{
    static const int rcs[] = { -1, -2 };     /* error, timeout */

    for (size_t i = 0; i < 2; i++) {
        scan_buffer_t snap;

        script_ok();
        fake_wpa_set_reply("SCAN", rcs[i], NULL);
        log_capture_begin();
        first_failure(&snap, 1500);
        (void)log_capture_end();
        CHECK_STR(snap.failure, "SCAN request failed");
    }
}

static void test_request_timeout(void)
{
    script_ok();
    fake_wpa_set_reply("SCAN", -2, NULL);
    log_capture_begin();
    CHECK_EQ_INT(rig_start(1), 0);
    /* The first SCAN times out, and the next slot (1000 ms later) tries again. */
    CHECK_EQ_INT(fake_wpa_wait_calls("SCAN", 2, 2500), 0);
    rig_stop();
    const char *log = log_capture_end();
    CHECK(log_contains(log, "wpa_ctrl_request('SCAN') timed out"));
    CHECK_STR(rig.buf.failure, "SCAN request failed");
    CHECK_EQ_INT(rig.buf.count, 0);
}

static void test_scan_not_accepted(void)
{
    scan_buffer_t snap;

    script_ok();
    fake_wpa_set_reply("SCAN", 0, "FAIL\n");
    log_capture_begin();
    first_failure(&snap, 1500);
    (void)log_capture_end();
    CHECK_STR(snap.failure, "SCAN not accepted");
}

static void test_scan_results_timeout(void)
{
    scan_buffer_t snap;

    script_ok();
    fake_wpa_set_reply("SCAN_RESULTS", -2, NULL);
    log_capture_begin();
    first_failure(&snap, 1500);
    (void)log_capture_end();
    CHECK_STR(snap.failure, "SCAN_RESULTS failed");
}

static void test_scan_results_fail_reply(void)
{
    scan_buffer_t snap;

    script_ok();
    fake_wpa_set_reply("SCAN_RESULTS", 0, "FAIL\n");
    log_capture_begin();
    first_failure(&snap, 1500);
    (void)log_capture_end();
    CHECK_STR(snap.failure, "SCAN_RESULTS failed");
}

static void test_scan_results_failure(void)
{
    scan_buffer_t snap;

    script_ok();
    fake_wpa_set_reply("SCAN_RESULTS", -1, NULL);
    log_capture_begin();
    first_failure(&snap, 1500);
    (void)log_capture_end();
    CHECK_STR(snap.failure, "SCAN_RESULTS failed");
    CHECK_EQ_INT(snap.count, 0);
}

static void test_monitor_lost(void)
{
    scan_buffer_t snap, next;

    script_ok();
    log_capture_begin();
    CHECK_EQ_INT(rig_start(0), 0);
    fake_wpa_break_monitor();
    fake_wpa_fail_open_at(1);                 /* and the re-attach fails */
    rig_run();
    CHECK_EQ_INT(wait_next_publish(0, 1500, &snap), 0);
    /* The next cycle re-attaches (no monitor left to drain) and scans. */
    CHECK_EQ_INT(wait_publish_of(0, snap.timestamp_ns, 2500, &next), 0);
    rig_stop();
    (void)log_capture_end();
    CHECK_STR(snap.failure, "monitor connection lost");
    CHECK_EQ_INT(next.count, 8);
}

static void test_broken_monitor_reattaches(void)
{
    script_ok();
    log_capture_begin();
    fake_wpa_break_monitor();                 /* init never calls pending */
    CHECK_EQ_INT(rig_start(1), 0);
    CHECK_EQ_INT(wait_publish(2000), 0);
    CHECK_EQ_INT(published_count(), 8);
    CHECK_EQ_INT(fake_wpa_open_count(), 2);   /* old monitor closed, new one open */
    rig_stop();
    const char *log = log_capture_end();
    CHECK(log_contains(log, "Monitor connection lost, attempting re-attach"));
    CHECK(log_contains(log, "Monitor connection re-attached successfully"));
    CHECK_EQ_INT(fake_wpa_open_count(), 0);
}

static void test_truncation_warning(void)
{
    script_ok();
    fake_wpa_set_reply_file("SCAN_RESULTS", "truncated-4096.txt");
    log_capture_begin();
    CHECK_EQ_INT(rig_start(1), 0);
    CHECK_EQ_INT(wait_publish(2000), 0);
    CHECK(published_count() >= 73);
    rig_stop();
    const char *log = log_capture_end();
    CHECK(log_contains(log, "near wpa_supplicant's 4096-byte cap"));
    CHECK_EQ_INT(rig.buf.truncated, 1);
}

static void test_cycle_publishes_link(void)
{
    script_ok();
    fake_wpa_set_reply_file("STATUS", "status-completed.txt");
    fake_wpa_set_reply_file("SIGNAL_POLL", "signal-poll.txt");
    log_capture_begin();
    CHECK_EQ_INT(rig_start(1), 0);
    CHECK_EQ_INT(wait_publish(2000), 0);
    rig_stop();                               /* joined: rig.buf is stable */
    (void)log_capture_end();
    CHECK_EQ_INT(rig.buf.count, 8);
    CHECK_EQ_INT(rig.buf.link.connected, 1);
    CHECK_STR(rig.buf.link.bssid, "02:00:00:00:00:60");
    CHECK_EQ_INT(rig.buf.link.has_signal, 1);
    CHECK_EQ_INT(rig.buf.link.rssi_dbm, -65);
    CHECK_EQ_INT(rig.buf.link.linkspeed_mbps, 72);
    CHECK_EQ_INT(rig.buf.cycle, 0);
    CHECK(rig.buf.scan_ms < 1000);
    CHECK_EQ_INT(rig.buf.truncated, 0);
    CHECK_EQ_INT(rig.buf.overruns, 0);
}

static void test_scan_time_excludes_link_query(void)
{
    scan_buffer_t snap;

    script_ok();
    fake_wpa_set_reply_file("STATUS", "status-completed.txt");
    fake_wpa_set_delay("SCAN", 150);          /* inside scan_ms */
    fake_wpa_set_delay("STATUS", 500);
    log_capture_begin();
    CHECK_EQ_INT(rig_start(1), 0);
    CHECK_EQ_INT(wait_next_publish(0, 3000, &snap), 0);
    uint64_t seen_ns = mono_ns();
    rig_stop();
    (void)log_capture_end();
    CHECK(snap.scan_ms >= 150 && snap.scan_ms < 450);
    CHECK(seen_ns - snap.timestamp_ns >= 400ULL * 1000000ULL);   /* stamped before STATUS */
}

static void test_cycle_is_the_schedule_slot(void)
{
    scan_buffer_t first, second;

    script_ok();
    fake_wpa_set_delay("STATUS", 1300);       /* every cycle overruns its 1000 ms slot */
    log_capture_begin();
    CHECK_EQ_INT(rig_start(1), 0);
    CHECK_EQ_INT(wait_next_publish(0, 3000, &first), 0);
    CHECK_EQ_INT(wait_next_publish(first.timestamp_ns, 4000, &second), 0);
    rig_stop();
    (void)log_capture_end();
    CHECK_EQ_INT(first.cycle, 0);
    CHECK_EQ_INT(first.overruns, 0);
    CHECK(second.overruns >= 1);              /* more under load */
    CHECK_EQ_INT(second.cycle, 1 + second.overruns);
}

static void test_failed_attempt_keeps_slot_and_skips(void)
{
    scan_buffer_t first, failed, second;

    script_ok();
    fake_wpa_set_delay("STATUS", 1300);       /* the first cycle overruns */
    log_capture_begin();
    CHECK_EQ_INT(rig_start(1), 0);
    CHECK_EQ_INT(wait_next_publish(0, 3000, &first), 0);
    fake_wpa_set_delay("STATUS", 0);
    fake_wpa_set_reply("SCAN_RESULTS", -1, NULL);   /* the next attempt fails, */
    fake_wpa_set_delay("SCAN_RESULTS", 1300);       /* and overruns too */
    CHECK_EQ_INT(wait_publish_of(1, first.timestamp_ns, 5000, &failed), 0);
    fake_wpa_set_delay("SCAN_RESULTS", 0);
    fake_wpa_set_reply_file("SCAN_RESULTS", "basic.txt");
    CHECK_EQ_INT(wait_publish_of(0, failed.timestamp_ns, 5000, &second), 0);
    rig_stop();
    (void)log_capture_end();
    /* The failed slot publishes the first overrun, and the next one the second. */
    CHECK_STR(failed.failure, "SCAN_RESULTS failed");
    CHECK(failed.overruns > first.overruns);
    CHECK_EQ_INT(failed.cycle - first.cycle, 1 + failed.overruns - first.overruns);
    CHECK(second.overruns > failed.overruns);
    CHECK_EQ_INT(second.cycle - failed.cycle, 1 + second.overruns - failed.overruns);
}

static void test_signal_poll_failure_keeps_link(void)
{
    script_ok();
    fake_wpa_set_reply_file("STATUS", "status-completed.txt");
    fake_wpa_set_reply("SIGNAL_POLL", -1, NULL);
    log_capture_begin();
    CHECK_EQ_INT(rig_start(1), 0);
    CHECK_EQ_INT(wait_publish(2000), 0);
    rig_stop();
    (void)log_capture_end();
    CHECK_EQ_INT(rig.buf.link.connected, 1);
    CHECK_STR(rig.buf.link.bssid, "02:00:00:00:00:60");
    CHECK_EQ_INT(rig.buf.link.has_signal, 0);
}

static void test_next_cycle_replaces_link_and_truncation(void)
{
    scan_buffer_t first, second;

    script_ok();
    fake_wpa_set_reply_file("SCAN_RESULTS", "truncated-4096.txt");
    fake_wpa_set_reply_file("STATUS", "status-completed.txt");
    log_capture_begin();
    CHECK_EQ_INT(rig_start(1), 0);
    CHECK_EQ_INT(wait_next_publish(0, 2000, &first), 0);
    fake_wpa_set_reply_file("SCAN_RESULTS", "basic.txt");
    fake_wpa_set_reply("STATUS", -1, NULL);
    CHECK_EQ_INT(wait_next_publish(first.timestamp_ns, 2500, &second), 0);
    rig_stop();
    (void)log_capture_end();
    CHECK_EQ_INT(first.link.connected, 1);
    CHECK_EQ_INT(first.truncated, 1);
    CHECK_EQ_INT(second.link.connected, 0);
    CHECK_STR(second.link.bssid, "");
    CHECK_EQ_INT(second.truncated, 0);
}

static void test_timeout_reopens_control_connection(void)
{
    scan_buffer_t first, second;

    script_ok();
    log_capture_begin();
    CHECK_EQ_INT(rig_start(0), 0);            /* init's STATUS still answers */
    fake_wpa_set_reply("STATUS", -2, NULL);   /* the cycle's STATUS times out */
    rig_run();
    CHECK_EQ_INT(wait_next_publish(0, 2000, &first), 0);
    /* The next cycle's requests only succeed on the replacement handle. */
    CHECK_EQ_INT(wait_next_publish(first.timestamp_ns, 2500, &second), 0);
    CHECK_EQ_INT(fake_wpa_open_count(), 2);   /* reopened, not leaked */
    rig_stop();
    const char *log = log_capture_end();
    CHECK(log_contains(log, "Reopened the control connection after 'STATUS' timed out"));
    CHECK_EQ_INT(second.count, 8);
    CHECK_EQ_INT(fake_wpa_open_count(), 0);
}

static void test_failed_reopen_recovers_next_request(void)
{
    scan_buffer_t snap;

    script_ok();
    fake_wpa_set_reply("SCAN_RESULTS", -2, NULL);
    log_capture_begin();
    CHECK_EQ_INT(rig_start(0), 0);
    fake_wpa_fail_open_at(1);                 /* the reopen after the timeout fails */
    rig_run();
    CHECK_EQ_INT(fake_wpa_wait_calls("SCAN_RESULTS", 1, 2000), 0);
    fake_wpa_set_reply_file("SCAN_RESULTS", "basic.txt");
    CHECK_EQ_INT(wait_publish_of(0, 0, 3000, &snap), 0);
    rig_stop();
    const char *log = log_capture_end();
    CHECK(log_contains(log, "Could not reopen the control connection"));
    CHECK_EQ_INT(snap.count, 8);              /* the next cycle reopened it */
    CHECK_EQ_INT(snap.cycle, 1);              /* the failed slot 0 still counts */
    CHECK_EQ_INT(snap.overruns, 0);
    CHECK_EQ_INT(fake_wpa_open_count(), 0);
}

static void test_link_not_connected_skips_signal_poll(void)
{
    script_ok();
    fake_wpa_set_reply_file("STATUS", "status-scanning.txt");
    fake_wpa_set_reply_file("SIGNAL_POLL", "signal-poll.txt");
    log_capture_begin();
    CHECK_EQ_INT(rig_start(1), 0);
    CHECK_EQ_INT(wait_publish(2000), 0);
    rig_stop();
    (void)log_capture_end();
    CHECK_EQ_INT(rig.buf.link.connected, 0);
    CHECK_STR(rig.buf.link.wpa_state, "SCANNING");
    CHECK_EQ_INT(rig.buf.link.has_signal, 0);
    CHECK_EQ_INT(fake_wpa_call_count("SIGNAL_POLL"), 0);
}

static void test_link_status_failure_still_publishes(void)
{
    script_ok();
    fake_wpa_set_reply("STATUS", -1, NULL);
    log_capture_begin();
    CHECK_EQ_INT(rig_start(1), 0);
    CHECK_EQ_INT(wait_publish(2000), 0);
    rig_stop();
    (void)log_capture_end();
    CHECK_EQ_INT(rig.buf.count, 8);
    CHECK_EQ_INT(rig.buf.link.connected, 0);
    CHECK_STR(rig.buf.link.wpa_state, "");
}

/* --- BSS width requests --------------------------------------------------- */

#define SSID_IE "0003616263"
#define PAD_20  "0000000000000000000000000000000000000000"
#define HT(ch, b1) "3d16" ch b1 PAD_20
#define VHT(w, c0, c1) "c003" w c0 c1
#define LOAD   "0b05" "0300" "80" "0000"
#define HEX_VHT80_LOAD SSID_IE VHT("01", "2a", "00") LOAD
#define HEX_HT40       SSID_IE HT("01", "05")
#define HEX_HT40_36    SSID_IE HT("24", "05")
/* A short HT element (no width) and a load of 9 stations, 25% */
#define HEX_LOAD_ONLY  SSID_IE "3d0124" "0b05" "0900" "40" "0000"

static const char *const basic_bssids[8] = {
    "02:00:00:00:00:10", "02:00:00:00:00:20", "02:00:00:00:00:30",
    "02:00:00:00:00:40", "02:00:00:00:00:50", "02:00:00:00:00:60",
    "02:00:00:00:00:70", "02:00:00:00:00:80",
};

static void bss_cmd(char *cmd, size_t size, int i)
{
    snprintf(cmd, size, "BSS %s MASK=0x402", basic_bssids[i]);
}

/** Every AP's reply empty: wpa_supplicant doesn't know it. */
static void script_bss_empty(void)
{
    for (int i = 0; i < 8; i++) {
        char cmd[64];

        bss_cmd(cmd, sizeof(cmd), i);
        fake_wpa_set_reply(cmd, 0, "");
    }
}

/** AP @p i's reply: its BSSID and the element hex @p hex. */
static void script_bss_ie(int i, const char *hex)
{
    static char body[4608];
    char        cmd[64];

    bss_cmd(cmd, sizeof(cmd), i);
    snprintf(body, sizeof(body), "bssid=%s\nie=%s\n", basic_bssids[i], hex);
    fake_wpa_set_reply(cmd, 0, body);
}

static int bss_calls(void)
{
    int n = 0;

    for (int i = 0; i < 8; i++) {
        char cmd[64];

        bss_cmd(cmd, sizeof(cmd), i);
        n += fake_wpa_call_count(cmd);
    }
    return n;
}

/** One publish. Returns the log. */
static const char *run_one_cycle(void)
{
    log_capture_begin();
    CHECK_EQ_INT(rig_start(1), 0);
    CHECK_EQ_INT(wait_publish(3000), 0);
    rig_stop();
    return log_capture_end();
}

static void check_all_unknown(void)
{
    for (size_t i = 0; i < rig.buf.count; i++) {
        CHECK_EQ_INT(rig.buf.entries[i].ies.width_mhz, 0);
        CHECK_EQ_INT(rig.buf.entries[i].ies.center_mhz, 0);
        CHECK_EQ_INT(rig.buf.entries[i].ies.has_load, 0);
    }
}

static void test_bss_widths_published(void)
{
    script_ok();
    script_bss_empty();
    script_bss_ie(6, HEX_VHT80_LOAD);
    script_bss_ie(0, HEX_HT40);

    const char *log = run_one_cycle();
    CHECK_EQ_INT(rig.buf.count, 8);
    for (size_t i = 0; i < 8; i++) {
        const ap_ies_t *ies = &rig.buf.entries[i].ies;

        if (i == 6) {
            CHECK_EQ_INT(ies->width_mhz, 80);
            CHECK_EQ_INT(ies->center_mhz, 5210);
            CHECK_EQ_INT(ies->has_load, 1);
            CHECK_EQ_INT(ies->stations, 3);
            CHECK_EQ_INT(ies->utilization_pct, 50);
        } else if (i == 0) {
            CHECK_EQ_INT(ies->width_mhz, 40);
            CHECK_EQ_INT(ies->center_mhz, 2422);
            CHECK_EQ_INT(ies->has_load, 0);
        } else {
            CHECK_EQ_INT(ies->width_mhz, 0);
            CHECK_EQ_INT(ies->center_mhz, 0);
            CHECK_EQ_INT(ies->has_load, 0);
        }
    }
    CHECK_EQ_INT(bss_calls(), 8);
    CHECK(log_contains(log, "Widths: 2 of 8 APs"));
    CHECK(!log_contains(log, "Width requests stopped"));
}

static void test_bss_unanswered_gives_unknown(void)
{
    script_ok();
    script_bss_empty();
    const char *log = run_one_cycle();
    CHECK_EQ_INT(rig.buf.count, 8);
    check_all_unknown();
    CHECK_EQ_INT(bss_calls(), 8);
    CHECK(log_contains(log, "Widths: 0 of 8 APs"));
    CHECK(!log_contains(log, "WARN"));
}

static void test_bss_refusal_stops_queries(void)
{
    script_ok();
    const char *log = run_one_cycle();
    CHECK_EQ_INT(rig.buf.count, 8);
    check_all_unknown();
    CHECK_EQ_INT(bss_calls(), 1);
    CHECK(log_contains(log, "Width requests stopped after 0 of 8 APs: request refused"));
}

static void test_bss_timeout_stops_queries(void)
{
    char cmd[64];

    script_ok();
    bss_cmd(cmd, sizeof(cmd), 0);
    fake_wpa_set_reply(cmd, -2, NULL);
    const char *log = run_one_cycle();
    CHECK_EQ_INT(rig.buf.count, 8);
    CHECK(rig.buf.failure == NULL);
    CHECK_EQ_INT(bss_calls(), 1);
    CHECK(log_contains(log, "Width requests stopped after 0 of 8 APs: request failed"));
    CHECK(!log_contains(log, "ERROR"));
    CHECK(!log_contains(log, "02:00:00"));
}

static void test_bss_timeout_with_failed_reopen_stops_queries(void)
{
    char cmd[64];

    script_ok();
    bss_cmd(cmd, sizeof(cmd), 0);
    fake_wpa_set_reply(cmd, -2, NULL);
    log_capture_begin();
    CHECK_EQ_INT(rig_start(0), 0);
    fake_wpa_fail_open_at(1);                 /* the reopen after the timeout */
    rig_run();
    CHECK_EQ_INT(wait_publish(3000), 0);
    rig_stop();
    const char *log = log_capture_end();
    CHECK_EQ_INT(rig.buf.count, 8);
    CHECK(rig.buf.failure == NULL);
    CHECK_EQ_INT(bss_calls(), 1);
    CHECK(log_contains(log, "Could not reopen the control connection"));
    CHECK(log_contains(log, "Width requests stopped after 0 of 8 APs: request failed"));
    CHECK(!log_contains(log, "ERROR"));
    CHECK(!log_contains(log, "02:00:00"));
}

static void test_bss_budget_stops_queries(void)
{
    script_ok();
    script_bss_empty();
    for (int i = 0; i < 8; i++) {
        char cmd[64];

        bss_cmd(cmd, sizeof(cmd), i);
        fake_wpa_set_delay(cmd, 150);
    }
    const char *log = run_one_cycle();
    CHECK_EQ_INT(rig.buf.count, 8);
    CHECK(bss_calls() >= 1 && bss_calls() <= 2);   /* 150 ms replies, 200 ms budget */
    CHECK(log_contains(log, "Width requests stopped after "));
    CHECK(log_contains(log, " of 8 APs: budget\n"));
    CHECK(!log_contains(log, "ERROR"));
}

static void test_bss_slow_last_reply_is_no_stop(void)
{
    char cmd[64];

    script_ok();
    script_bss_empty();
    bss_cmd(cmd, sizeof(cmd), 7);
    fake_wpa_set_delay(cmd, 300);
    const char *log = run_one_cycle();
    CHECK_EQ_INT(bss_calls(), 8);
    CHECK(!log_contains(log, "Width requests stopped"));
    CHECK(!log_contains(log, "WARN"));
}

static void test_link_failure_skips_widths(void)
{
    script_ok();
    script_bss_empty();
    fake_wpa_set_reply("STATUS", -2, NULL);
    const char *log = run_one_cycle();
    CHECK_EQ_INT(rig.buf.count, 8);
    CHECK_EQ_INT(bss_calls(), 0);
    CHECK(log_contains(log, "Width requests stopped after 0 of 8 APs: link query failed"));
}

static void test_signal_poll_failure_skips_widths(void)
{
    script_ok();
    script_bss_empty();
    fake_wpa_set_reply_file("STATUS", "status-completed.txt");
    fake_wpa_set_reply("SIGNAL_POLL", -2, NULL);
    const char *log = run_one_cycle();
    CHECK_EQ_INT(rig.buf.count, 8);
    CHECK(rig.buf.failure == NULL);
    CHECK_EQ_INT(bss_calls(), 0);
    CHECK(log_contains(log, "Width requests stopped after 0 of 8 APs: link query failed"));
}

static void test_bss_full_buffer_reply_is_unknown(void)
{
    static char  hex[4608];
    const size_t n = 1017 * 4;

    /* The reply is cut at 4095 bytes, on an element boundary and before the
       VHT element: its prefix alone would parse as 20 MHz. */
    script_ok();
    script_bss_empty();
    for (size_t i = 0; i < n; i += 4) {
        memcpy(hex + i, "dd00", 4);
    }
    snprintf(hex + n, sizeof(hex) - n, "%s", VHT("01", "2a", "00") "dd00dd00");
    script_bss_ie(6, hex);
    const char *log = run_one_cycle();
    CHECK_EQ_INT(rig.buf.count, 8);
    check_all_unknown();
    CHECK_EQ_INT(bss_calls(), 8);
    CHECK(log_contains(log, "Widths: 0 of 8 APs"));
    CHECK(!log_contains(log, "WARN"));
}

static void test_bss_fail_reply_stops_queries(void)
{
    char cmd[64];

    script_ok();
    script_bss_empty();
    script_bss_ie(0, HEX_HT40);
    bss_cmd(cmd, sizeof(cmd), 1);
    fake_wpa_set_reply(cmd, 0, "FAIL\n");
    const char *log = run_one_cycle();
    CHECK_EQ_INT(rig.buf.count, 8);
    CHECK_EQ_INT(bss_calls(), 2);
    CHECK_EQ_INT(rig.buf.entries[0].ies.width_mhz, 40);
    CHECK_EQ_INT(rig.buf.entries[0].ies.center_mhz, 2422);
    for (size_t i = 1; i < 8; i++) {
        CHECK_EQ_INT(rig.buf.entries[i].ies.width_mhz, 0);
    }
    CHECK(log_contains(log, "Width requests stopped after 1 of 8 APs: request refused"));
}

static void test_bss_log_is_quiet(void)
{
    char cmd[64];

    script_ok();
    script_bss_empty();
    script_bss_ie(6, HEX_VHT80_LOAD);
    bss_cmd(cmd, sizeof(cmd), 7);
    fake_wpa_set_reply(cmd, -1, NULL);
    const char *log = run_one_cycle();
    CHECK(log_contains(log, "Width requests stopped"));
    CHECK(!log_contains(log, HEX_VHT80_LOAD));
    CHECK(!log_contains(log, "02:00:00"));
    CHECK(!log_contains(log, "ERROR"));
}

/**
 * Make SCAN_RESULTS fail and wait for a failed publish after @p after. Until
 * resume_results() no cycle sends `BSS`, so the test can rescript the replies.
 * @return The failed publish's timestamp_ns.
 */
static uint64_t hold_results(uint64_t after)
{
    scan_buffer_t snap;

    fake_wpa_set_reply("SCAN_RESULTS", -1, NULL);
    CHECK_EQ_INT(wait_publish_of(1, after, 3000, &snap), 0);
    return snap.timestamp_ns;
}

static void resume_results(void)
{
    fake_wpa_set_reply_file("SCAN_RESULTS", "basic.txt");
}

static void test_failed_scan_does_not_age_cache(void)
{
    scan_buffer_t snap;
    char          cmd[64];
    uint64_t      after;

    script_ok();
    script_bss_empty();
    script_bss_ie(6, HEX_VHT80_LOAD);
    log_capture_begin();
    CHECK_EQ_INT(rig_start(1), 0);
    CHECK_EQ_INT(wait_next_publish(0, 3000, &snap), 0);
    CHECK_EQ_INT(snap.entries[6].ies.width_mhz, 80);
    fake_wpa_set_reply("SCAN_RESULTS", -1, NULL);
    after = snap.timestamp_ns;
    for (int n = 0; n < WIDTH_CACHE_SCANS; n++) {
        CHECK_EQ_INT(wait_publish_of(1, after, 3000, &snap), 0);
        after = snap.timestamp_ns;
    }
    bss_cmd(cmd, sizeof(cmd), 6);
    fake_wpa_set_reply(cmd, 0, "");
    fake_wpa_set_reply_file("SCAN_RESULTS", "basic.txt");
    CHECK_EQ_INT(wait_publish_of(0, after, 3000, &snap), 0);
    rig_stop();
    (void)log_capture_end();
    CHECK_EQ_INT(snap.entries[6].ies.width_mhz, 80);
    CHECK_EQ_INT(snap.entries[6].ies.center_mhz, 5210);
    CHECK_EQ_INT(snap.entries[6].ies.has_load, 0);
}

static void test_empty_scan_does_not_age_cache(void)
{
    scan_buffer_t snap;
    char          cmd[64];
    uint64_t      after;
    int           empty = 0;

    script_ok();
    script_bss_empty();
    script_bss_ie(6, HEX_VHT80_LOAD);
    log_capture_begin();
    CHECK_EQ_INT(rig_start(1), 0);
    CHECK_EQ_INT(wait_next_publish(0, 3000, &snap), 0);
    CHECK_EQ_INT(snap.entries[6].ies.width_mhz, 80);
    fake_wpa_set_reply_file("SCAN_RESULTS", "empty.txt");
    after = snap.timestamp_ns;
    for (int tries = 0; empty <= WIDTH_CACHE_SCANS && tries < 12; tries++) {
        if (wait_publish_of(0, after, 3000, &snap) != 0) {
            break;
        }
        after = snap.timestamp_ns;
        empty += snap.count == 0;
    }
    CHECK_EQ_INT(empty, WIDTH_CACHE_SCANS + 1);
    bss_cmd(cmd, sizeof(cmd), 6);
    fake_wpa_set_reply(cmd, 0, "");
    resume_results();
    for (int tries = 0; tries < 3; tries++) {
        if (wait_publish_of(0, after, 3000, &snap) != 0 || snap.count != 0) {
            break;
        }
        after = snap.timestamp_ns;
    }
    rig_stop();
    (void)log_capture_end();
    CHECK_EQ_INT(snap.count, 8);
    CHECK_EQ_INT(snap.entries[6].ies.width_mhz, 80);
    CHECK_EQ_INT(snap.entries[6].ies.center_mhz, 5210);
    CHECK_EQ_INT(snap.entries[6].ies.has_load, 0);
}

static void test_cached_width_does_not_stop_requests(void)
{
    scan_buffer_t first, second;
    char          cmd[64];

    script_ok();
    script_bss_empty();
    script_bss_ie(6, HEX_VHT80_LOAD);
    bss_cmd(cmd, sizeof(cmd), 6);
    log_capture_begin();
    CHECK_EQ_INT(rig_start(1), 0);
    CHECK_EQ_INT(wait_next_publish(0, 3000, &first), 0);
    uint64_t held = hold_results(first.timestamp_ns);
    int calls_held = fake_wpa_call_count(cmd);
    script_bss_ie(6, HEX_HT40_36);
    resume_results();
    CHECK_EQ_INT(wait_publish_of(0, held, 3000, &second), 0);
    int calls_after = fake_wpa_call_count(cmd);
    rig_stop();
    (void)log_capture_end();
    CHECK_EQ_INT(first.entries[6].ies.width_mhz, 80);
    CHECK(calls_held >= 1);
    CHECK(calls_after > calls_held);            /* asked with a width cached */
    CHECK_EQ_INT(second.entries[6].ies.width_mhz, 40);
    CHECK_EQ_INT(second.entries[6].ies.center_mhz, 5190);
}

static void test_budget_stop_uses_cache(void)
{
    scan_buffer_t first, second;

    script_ok();
    script_bss_empty();
    script_bss_ie(6, HEX_VHT80_LOAD);
    log_capture_begin();
    CHECK_EQ_INT(rig_start(1), 0);
    CHECK_EQ_INT(wait_next_publish(0, 3000, &first), 0);
    uint64_t held = hold_results(first.timestamp_ns);
    for (int i = 0; i < 8; i++) {
        char cmd[64];

        bss_cmd(cmd, sizeof(cmd), i);
        fake_wpa_set_delay(cmd, 150);           /* 200 ms budget: AP 6 isn't asked */
    }
    resume_results();
    CHECK_EQ_INT(wait_publish_of(0, held, 3000, &second), 0);
    rig_stop();
    const char *log = log_capture_end();
    CHECK(log_contains(log, " of 8 APs: budget\n"));
    CHECK(log_contains(log, "Widths: 0 of 8 APs"));   /* only a budget cycle reads none */
    CHECK_EQ_INT(first.entries[6].ies.has_load, 1);
    CHECK_EQ_INT(second.entries[6].ies.width_mhz, 80);
    CHECK_EQ_INT(second.entries[6].ies.center_mhz, 5210);
    CHECK_EQ_INT(second.entries[6].ies.has_load, 0);
    CHECK_EQ_INT(second.entries[5].ies.width_mhz, 0);
}

static void test_load_without_width_keeps_cached_width(void)
{
    scan_buffer_t first, second;

    script_ok();
    script_bss_empty();
    script_bss_ie(6, HEX_VHT80_LOAD);
    log_capture_begin();
    CHECK_EQ_INT(rig_start(1), 0);
    CHECK_EQ_INT(wait_next_publish(0, 3000, &first), 0);
    uint64_t held = hold_results(first.timestamp_ns);
    script_bss_ie(6, HEX_LOAD_ONLY);
    resume_results();
    CHECK_EQ_INT(wait_publish_of(0, held, 3000, &second), 0);
    rig_stop();
    const char *log = log_capture_end();
    CHECK_EQ_INT(second.entries[6].ies.width_mhz, 80);
    CHECK_EQ_INT(second.entries[6].ies.center_mhz, 5210);
    CHECK_EQ_INT(second.entries[6].ies.has_load, 1);
    CHECK_EQ_INT(second.entries[6].ies.stations, 9);
    CHECK_EQ_INT(second.entries[6].ies.utilization_pct, 25);
    CHECK(log_contains(log, "Widths: 0 of 8 APs"));
}

static void test_init_fails_when_open_fails(void)
{
    scan_buffer_t buf;
    pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
    pthread_cond_t c = PTHREAD_COND_INITIALIZER;

    fake_wpa_reset();
    log_capture_begin();
    fake_wpa_fail_open_at(1);                 /* control connection */
    CHECK(wifi_scanner_init(CTRL_PATH, 1000, &buf, &m, &c) == NULL);
    CHECK_EQ_INT(fake_wpa_open_count(), 0);

    fake_wpa_fail_open_at(2);                 /* monitor connection */
    CHECK(wifi_scanner_init(CTRL_PATH, 1000, &buf, &m, &c) == NULL);
    CHECK_EQ_INT(fake_wpa_open_count(), 0);   /* control connection closed */
    const char *log = log_capture_end();
    CHECK(log_contains(log, "failed for control connection"));
    CHECK(log_contains(log, "failed for monitor connection"));
}

static void test_get_country(void)
{
    char cc[3];

    script_ok();
    log_capture_begin();
    CHECK_EQ_INT(rig_start(0), 0);
    fake_wpa_set_reply("GET country", 0, "CA\n");
    CHECK_EQ_INT(wifi_scanner_get_country(rig.scanner, cc, sizeof(cc)), 0);
    CHECK_STR(cc, "CA");
    fake_wpa_set_reply("GET country", 0, "FAIL\n");
    CHECK_EQ_INT(wifi_scanner_get_country(rig.scanner, cc, sizeof(cc)), -1);
    rig_stop();
    (void)log_capture_end();
}

int main(void)
{
    RUN(test_cycle_publishes);
    RUN(test_fail_busy_still_reads_results);
    RUN(test_scan_failed_event);
    RUN(test_scan_event_timeout);
    RUN(test_scan_request_errors);
    RUN(test_request_timeout);
    RUN(test_scan_not_accepted);
    RUN(test_scan_results_failure);
    RUN(test_scan_results_timeout);
    RUN(test_scan_results_fail_reply);
    RUN(test_monitor_lost);
    RUN(test_broken_monitor_reattaches);
    RUN(test_truncation_warning);
    RUN(test_cycle_publishes_link);
    RUN(test_scan_time_excludes_link_query);
    RUN(test_cycle_is_the_schedule_slot);
    RUN(test_failed_attempt_keeps_slot_and_skips);
    RUN(test_signal_poll_failure_keeps_link);
    RUN(test_next_cycle_replaces_link_and_truncation);
    RUN(test_timeout_reopens_control_connection);
    RUN(test_failed_reopen_recovers_next_request);
    RUN(test_link_not_connected_skips_signal_poll);
    RUN(test_link_status_failure_still_publishes);
    RUN(test_bss_widths_published);
    RUN(test_bss_unanswered_gives_unknown);
    RUN(test_bss_refusal_stops_queries);
    RUN(test_bss_timeout_stops_queries);
    RUN(test_bss_timeout_with_failed_reopen_stops_queries);
    RUN(test_bss_budget_stops_queries);
    RUN(test_bss_slow_last_reply_is_no_stop);
    RUN(test_link_failure_skips_widths);
    RUN(test_signal_poll_failure_skips_widths);
    RUN(test_bss_full_buffer_reply_is_unknown);
    RUN(test_bss_fail_reply_stops_queries);
    RUN(test_bss_log_is_quiet);
    RUN(test_failed_scan_does_not_age_cache);
    RUN(test_empty_scan_does_not_age_cache);
    RUN(test_cached_width_does_not_stop_requests);
    RUN(test_budget_stop_uses_cache);
    RUN(test_load_without_width_keeps_cached_width);
    RUN(test_init_fails_when_open_fails);
    RUN(test_get_country);
    return test_finish();
}
