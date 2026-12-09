/**
 * @file wifi_scanner.c
 * @brief Wi-Fi scanning implementation using the wpa_supplicant control interface.
 *
 * This is the core module that interfaces with the Wi-Fi hardware (via
 * wpa_supplicant) to perform periodic spectrum scans. The implementation
 * uses the QNX-provided libwpactrl library (WPA Control Interface).
 *
 * =========================================================================
 * KEY wpa_ctrl API REFERENCE (QNX SDP 8.0)
 * =========================================================================
 *
 *   #include <wpa_ctrl-2.11.h>   (versioned name in the QNX SDP)
 *
 *   struct wpa_ctrl *wpa_ctrl_open(const char *ctrl_path);
 *     - Opens a connection to wpa_supplicant's UNIX domain socket.
 *     - Returns NULL on failure.
 *
 *   void wpa_ctrl_close(struct wpa_ctrl *ctrl);
 *     - Closes the connection.
 *
 *   int wpa_ctrl_attach(struct wpa_ctrl *ctrl);
 *     - Registers for unsolicited event messages (e.g., scan complete).
 *     - Returns 0 on success.
 *
 *   int wpa_ctrl_detach(struct wpa_ctrl *ctrl);
 *     - Unregisters from event messages.
 *
 *   int wpa_ctrl_request(struct wpa_ctrl *ctrl,
 *                        const char *cmd, size_t cmd_len,
 *                        char *reply, size_t *reply_len,
 *                        void (*msg_cb)(char *msg, size_t len));
 *     - Sends a command string and receives the reply.
 *     - Blocks for up to 10 seconds waiting for a response.
 *     - Returns 0 on success, -1 on error, -2 on timeout.
 *
 *   int wpa_ctrl_pending(struct wpa_ctrl *ctrl);
 *     - Returns 1 if there are pending event messages, 0 otherwise.
 *
 *   int wpa_ctrl_recv(struct wpa_ctrl *ctrl,
 *                     char *reply, size_t *reply_len);
 *     - Receives one pending event message.
 *
 * =========================================================================
 * SCAN_RESULTS
 * =========================================================================
 *
 *   The SCAN_RESULTS reply is parsed by scan_parse_results(). scan_parse.c
 *   documents its format.
 *
 * =========================================================================
 */

#include "wifi_scanner.h"
#include "logger.h"
#include "scan_parse.h"
#include "schedule.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <time.h>
#include <poll.h>
#include <pthread.h>

/*
 * On QNX, use the SDP's own header from the "WPA2/WPA3/IEEE 802.1X Supplicant
 * 2.11 for use with io-sock" package. It's installed versioned, as
 * $QNX_TARGET/usr/include/wpa_ctrl-2.11.h (there's no plain wpa_ctrl.h), and
 * must match libwpactrl-2.11 (see WPA_SUPPLICANT_VERSION in CMakeLists.txt).
 * It declares QNX-only API (e.g. wpa_ctrl_set_cmd_timeout()) that upstream
 * hostap headers lack, so don't substitute one.
 *
 * Non-QNX host builds (syntax checks, parser tests) get these prototypes
 * only and must link stub implementations.
 */
#ifdef __QNX__
#include <wpa_ctrl-2.11.h>
#include <sys/neutrino.h>   /* TimerTimeout(), _NTO_TIMEOUT_NANOSLEEP */
#else
struct wpa_ctrl;
struct wpa_ctrl *wpa_ctrl_open(const char *ctrl_path);
void             wpa_ctrl_close(struct wpa_ctrl *ctrl);
int              wpa_ctrl_attach(struct wpa_ctrl *ctrl);
int              wpa_ctrl_detach(struct wpa_ctrl *ctrl);
int              wpa_ctrl_request(struct wpa_ctrl *ctrl,
                                  const char *cmd, size_t cmd_len,
                                  char *reply, size_t *reply_len,
                                  void (*msg_cb)(char *msg, size_t len));
int              wpa_ctrl_pending(struct wpa_ctrl *ctrl);
int              wpa_ctrl_recv(struct wpa_ctrl *ctrl,
                               char *reply, size_t *reply_len);
int              wpa_ctrl_get_fd(struct wpa_ctrl *ctrl);
#endif

/**
 * Reply buffer size for wpa_ctrl_request().
 *
 * wpa_supplicant builds most control replies, SCAN_RESULTS included, in a
 * fixed 4096-byte buffer and silently stops adding rows when it is full
 * (roughly 50-60 APs). A larger client buffer does not help. We keep 4096 and
 * detect a full reply so truncation shows up in the log instead of skewing
 * the analysis without warning.
 */
#define WPA_REPLY_BUF_SIZE        4096

/** A reply this close to the server's 4096-byte cap is assumed truncated. */
#define WPA_REPLY_TRUNC_THRESHOLD (WPA_REPLY_BUF_SIZE - 128)

/* =========================================================================
 * Scanner Context (opaque struct defined in header)
 * ========================================================================= */

struct wifi_scanner {
    struct wpa_ctrl  *ctrl_conn;      /**< Command connection to wpa_supplicant */
    struct wpa_ctrl  *monitor_conn;   /**< Event monitoring connection */

    char              ctrl_path[WPA_CTRL_PATH_MAX]; /**< Control socket path */

    scan_buffer_t    *shared_buffer;  /**< Pointer to shared scan results */
    pthread_mutex_t  *buffer_mutex;   /**< Mutex protecting shared_buffer */
    pthread_cond_t   *buffer_cond;    /**< Condition var for new-data signal */

    /**
     * Private staging area. Results are parsed here without holding the
     * mutex, then copied into shared_buffer under it, which keeps the
     * critical section (and any priority-inheritance boost) short.
     */
    scan_result_t     staging[MAX_SCAN_RESULTS];

    uint32_t          period_ms;      /**< Fixed scan period (SCAN request to SCAN request) */
    uint64_t          cycles;         /**< Completed schedule slots */
    uint64_t          overruns;       /**< Slots skipped because a cycle ran past its deadline */
    uint32_t          unpublished_skips;
    int64_t           max_lateness_ns; /**< Worst wake-up lateness vs. deadline */
    uint32_t          wake_tolerance_ns; /**< 0: tick-aligned sleep; else high-res timer */

    volatile int      running;        /**< Flag to control the scan loop */
};

/* =========================================================================
 * Internal Helper: Absolute-Deadline Sleep
 * ========================================================================= */

/**
 * @brief Sleep until an absolute CLOCK_MONOTONIC deadline.
 *
 * tolerance_ns == 0: clock_nanosleep(TIMER_ABSTIME), tick-aligned expiry.
 * tolerance_ns  > 0: (QNX) high-resolution timer. Set the thread's timeout
 * tolerance, then block in STATE_NANOSLEEP until the absolute deadline.
 * Both are cancellation points.
 *
 * @return 0 on success, or an errno value (EINTR is returned to the caller).
 */
static int sleep_until(const struct timespec *deadline, uint32_t tolerance_ns)
{
#ifdef __QNX__
    if (tolerance_ns > 0) {
        uint64_t tol    = tolerance_ns;
        uint64_t abs_ns = (uint64_t)deadline->tv_sec * (uint64_t)NSEC_PER_SEC +
                          (uint64_t)deadline->tv_nsec;

        if (TimerTimeout(CLOCK_MONOTONIC, TIMER_TOLERANCE, NULL, &tol, NULL) == -1) {
            return errno;
        }
        if (TimerTimeout(CLOCK_MONOTONIC, _NTO_TIMEOUT_NANOSLEEP | TIMER_ABSTIME,
                         NULL, &abs_ns, NULL) == -1) {
            return errno;
        }
        return 0;
    }
#else
    (void)tolerance_ns;
#endif
    return clock_nanosleep(CLOCK_MONOTONIC, (int)TIMER_ABSTIME, deadline, NULL);
}

/* =========================================================================
 * Internal Helper: Send Command to wpa_supplicant
 * ========================================================================= */

/**
 * @brief Send a command string to wpa_supplicant and receive the reply.
 *
 * This is a thin wrapper around wpa_ctrl_request() with logging.
 *
 * @param ctrl       wpa_ctrl control connection.
 * @param cmd        Command string (e.g., "SCAN", "SCAN_RESULTS").
 * @param reply      Buffer to receive the reply.
 * @param reply_len  In: size of reply buffer. Out: length of received reply.
 * @return 0 on success, -2 on a timeout, -1 on another error.
 */
static int send_wpa_command(struct wpa_ctrl *ctrl, const char *cmd,
                            char *reply, size_t *reply_len)
{
    int rc;

    LOG_DBG("Sending wpa_supplicant command: %s", cmd);

    rc = wpa_ctrl_request(ctrl, cmd, strlen(cmd), reply, reply_len, NULL);

    if (rc == -2) {
        LOG_ERR("wpa_ctrl_request('%s') timed out", cmd);
        return -2;
    } else if (rc < 0) {
        LOG_ERR("wpa_ctrl_request('%s') failed: rc=%d", cmd, rc);
        return -1;
    }

    /* Null-terminate the reply for safe string operations. */
    if (*reply_len < WPA_REPLY_BUF_SIZE) {
        reply[*reply_len] = '\0';
    } else {
        reply[WPA_REPLY_BUF_SIZE - 1] = '\0';
    }

    return 0;
}

/**
 * @brief Replace the control connection (closed first, if any).
 *
 * Cancellation is held off throughout: a cancel inside close or open would
 * leave ctrl_conn pointing at a freed handle, which shutdown closes again.
 * @return 0, or -1 with errno set and ctrl_conn NULL.
 */
static int reopen_ctrl(wifi_scanner_t *scanner)
{
    int state;
    int err;

    pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, &state);
    if (scanner->ctrl_conn) {
        wpa_ctrl_close(scanner->ctrl_conn);
        scanner->ctrl_conn = NULL;
    }
    scanner->ctrl_conn = wpa_ctrl_open(scanner->ctrl_path);
    err = errno;
    pthread_setcancelstate(state, NULL);
    errno = err;
    return scanner->ctrl_conn ? 0 : -1;
}

/**
 * After a timeout the reply may still arrive, and the next request would
 * read it as its own, so the connection is replaced. A connection that
 * couldn't be reopened is retried on the next request.
 * @return 0 on success, -1 on error (including a timeout).
 */
static int send_command(wifi_scanner_t *scanner, const char *cmd,
                        char *reply, size_t *reply_len)
{
    int rc;

    if (!scanner->ctrl_conn) {
        if (reopen_ctrl(scanner) != 0) {
            LOG_ERR("Could not reopen the control connection: %s", strerror(errno));
            return -1;
        }
        LOG_INF("Control connection reopened");
    }

    rc = send_wpa_command(scanner->ctrl_conn, cmd, reply, reply_len);
    if (rc == -2) {
        if (reopen_ctrl(scanner) == 0) {
            LOG_WRN("Reopened the control connection after '%s' timed out", cmd);
        } else {
            LOG_ERR("Could not reopen the control connection: %s", strerror(errno));
        }
        return -1;
    }
    return rc;
}

/* =========================================================================
 * Internal Helper: Re-attach Monitor Connection
 * ========================================================================= */

/**
 * @brief Re-establish the monitor connection if it has been dropped.
 *
 * wpa_supplicant silently detaches monitor connections whose outgoing
 * socket buffer overflows (e.g., events accumulated during our sleep
 * interval). When this happens, wpa_ctrl_pending() starts returning -1.
 * The only recovery is to close the old connection and open+attach a new one.
 *
 * @param scanner  Scanner context.
 * @return 0 on success, -1 if re-attachment failed.
 */
static int reattach_monitor(wifi_scanner_t *scanner)
{
    LOG_WRN("Monitor connection lost, attempting re-attach");

    if (scanner->monitor_conn) {
        wpa_ctrl_detach(scanner->monitor_conn);
        wpa_ctrl_close(scanner->monitor_conn);
        scanner->monitor_conn = NULL;
    }

    scanner->monitor_conn = wpa_ctrl_open(scanner->ctrl_path);
    if (!scanner->monitor_conn) {
        LOG_ERR("wpa_ctrl_open(%s) failed during re-attach: %s",
                scanner->ctrl_path, strerror(errno));
        return -1;
    }

    if (wpa_ctrl_attach(scanner->monitor_conn) != 0) {
        LOG_ERR("wpa_ctrl_attach failed during re-attach");
        wpa_ctrl_close(scanner->monitor_conn);
        scanner->monitor_conn = NULL;
        return -1;
    }

    LOG_INF("Monitor connection re-attached successfully");
    return 0;
}

/* =========================================================================
 * Internal Helper: Drain Pending Monitor Events
 * ========================================================================= */

/**
 * @brief Drain all pending events from the monitor connection.
 *
 * Must be called before issuing a new SCAN command so that
 * wait_for_scan_complete() only sees events from the new scan, not
 * stale leftovers from wpa_supplicant's background activity.
 *
 * If wpa_ctrl_pending() returns -1 (broken connection), triggers
 * automatic re-attachment.
 *
 * @param scanner  Scanner context with the monitor connection.
 * @return 0 if the monitor connection is healthy, -1 if broken and
 *         re-attachment failed.
 */
static int drain_pending_events(wifi_scanner_t *scanner)
{
    char event_buf[256];
    size_t event_len;
    int drained = 0;
    int rc;

    /* A re-attach that failed last cycle left no monitor connection. */
    if (!scanner->monitor_conn && reattach_monitor(scanner) != 0) {
        return -1;
    }

    while ((rc = wpa_ctrl_pending(scanner->monitor_conn)) > 0) {
        event_len = sizeof(event_buf) - 1;
        if (wpa_ctrl_recv(scanner->monitor_conn, event_buf, &event_len) == 0) {
            event_buf[event_len] = '\0';
            drained++;
            LOG_DBG("Drained stale event: %s", event_buf);
        } else {
            break;
        }
    }

    if (rc < 0) {
        LOG_WRN("wpa_ctrl_pending returned error -- monitor connection is broken");
        return reattach_monitor(scanner);
    }

    if (drained > 0) {
        LOG_DBG("Drained %d stale event(s) from monitor connection", drained);
    }

    return 0;
}

/* Why a cycle published no results (scan_buffer_t.failure, JSON scan_failed). */
#define FAIL_MONITOR      "monitor connection lost"
#define FAIL_SCAN_REQUEST "SCAN request failed"
#define FAIL_SCAN_REFUSED "SCAN not accepted"
#define FAIL_NO_EVENT     "no scan results event"
#define FAIL_DRIVER       "scan failed in the driver"
#define FAIL_RESULTS      "SCAN_RESULTS failed"

/* =========================================================================
 * Internal Helper: Wait for Scan Completion Event
 * ========================================================================= */

/**
 * @brief Wait for the CTRL-EVENT-SCAN-RESULTS event on the monitor connection.
 *
 * After sending a SCAN command, wpa_supplicant performs the scan
 * asynchronously. When complete, it sends one of:
 *   <3>CTRL-EVENT-SCAN-RESULTS   (success)
 *   <3>CTRL-EVENT-SCAN-FAILED    (driver/firmware error)
 *
 * Blocks in poll() on the monitor socket (wpa_ctrl_get_fd()), so the thread
 * sleeps until an event arrives and wakes as soon as it does. The total
 * wait is bounded by SCAN_COMPLETE_TIMEOUT_MS against an absolute
 * CLOCK_MONOTONIC deadline, so unrelated events (state changes, BSS
 * added/removed) don't extend it. poll() is a cancellation point.
 *
 * @param scanner  Scanner context with the monitor connection.
 * @return NULL once the scan-complete event arrives, else why it didn't
 *         (FAIL_DRIVER, FAIL_NO_EVENT or FAIL_MONITOR).
 */
static const char *wait_for_scan_complete(wifi_scanner_t *scanner)
{
    char            event_buf[256];
    size_t          event_len;
    struct timespec deadline;
    struct timespec now;
    struct pollfd   pfd;
    int             rc;

    pfd.fd     = wpa_ctrl_get_fd(scanner->monitor_conn);
    pfd.events = POLLIN;
    if (pfd.fd < 0) {
        LOG_ERR("wpa_ctrl_get_fd failed on monitor connection");
        return FAIL_MONITOR;
    }

    clock_gettime(CLOCK_MONOTONIC, &deadline);
    ts_add_ms(&deadline, SCAN_COMPLETE_TIMEOUT_MS);

    while (scanner->running) {
        int64_t remaining_ns;

        clock_gettime(CLOCK_MONOTONIC, &now);
        remaining_ns = ts_diff_ns(&deadline, &now);
        if (remaining_ns <= 0) {
            break;
        }

        /* Round up so we never spin on a sub-millisecond remainder. */
        pfd.revents = 0;
        rc = poll(&pfd, 1, (int)((remaining_ns + 999999) / 1000000));
        if (rc < 0) {
            if (errno == EINTR) {
                continue;
            }
            LOG_ERR("poll on monitor socket failed: %s", strerror(errno));
            return FAIL_MONITOR;
        }
        if (rc == 0) {
            break;                              /* timed out */
        }
        if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) {
            LOG_ERR("Monitor socket error (revents=0x%x)", (unsigned)pfd.revents);
            if (reattach_monitor(scanner) != 0) {
                return FAIL_MONITOR;
            }
            LOG_WRN("Monitor re-attached, but scan event was likely lost");
            return FAIL_MONITOR;
        }

        /* Drain everything that's queued; return on the first verdict. */
        while ((rc = wpa_ctrl_pending(scanner->monitor_conn)) > 0) {
            event_len = sizeof(event_buf) - 1;
            if (wpa_ctrl_recv(scanner->monitor_conn, event_buf, &event_len) != 0) {
                break;
            }
            event_buf[event_len] = '\0';
            LOG_DBG("Monitor event: %s", event_buf);

            if (strstr(event_buf, "CTRL-EVENT-SCAN-RESULTS")) {
                LOG_DBG("Scan complete event received");
                return NULL;
            }
            if (strstr(event_buf, "CTRL-EVENT-SCAN-FAILED")) {
                LOG_ERR("Scan failed at driver/firmware level");
                return FAIL_DRIVER;
            }
        }

        if (rc < 0) {
            LOG_ERR("Monitor connection broken while waiting for scan event");
            if (reattach_monitor(scanner) != 0) {
                return FAIL_MONITOR;
            }
            LOG_WRN("Monitor re-attached, but scan event was likely lost");
            return FAIL_MONITOR;
        }
    }

    if (scanner->running) {
        LOG_WRN("Timed out waiting for scan completion (%d ms)",
                SCAN_COMPLETE_TIMEOUT_MS);
    }
    return FAIL_NO_EVENT;
}

/* =========================================================================
 * Internal Helper: Query the Association
 * ========================================================================= */

/**
 * @brief Fill @p out from STATUS, and SIGNAL_POLL when associated.
 *
 * @p reply is the caller's scratch buffer (WPA_REPLY_BUF_SIZE). A failed
 * request leaves @p out zeroed or without a signal, never stale.
 */
static void query_link(wifi_scanner_t *scanner, char *reply, link_info_t *out)
{
    size_t reply_len = WPA_REPLY_BUF_SIZE - 1;

    memset(out, 0, sizeof(*out));
    if (send_command(scanner, "STATUS", reply, &reply_len) != 0) {
        return;
    }
    scan_parse_status(reply, out);
    if (!out->connected) {
        return;
    }
    reply_len = WPA_REPLY_BUF_SIZE - 1;
    if (send_command(scanner, "SIGNAL_POLL", reply, &reply_len) == 0) {
        scan_parse_signal_poll(reply, out);
    }
}

/* =========================================================================
 * Public API Implementation
 * ========================================================================= */

wifi_scanner_t *wifi_scanner_init(const char *ctrl_path,
                                  uint32_t period_ms,
                                  scan_buffer_t *shared_buffer,
                                  pthread_mutex_t *buffer_mutex,
                                  pthread_cond_t *buffer_cond)
{
    wifi_scanner_t *scanner;

    if (!ctrl_path || ctrl_path[0] == '\0' ||
        strlen(ctrl_path) >= WPA_CTRL_PATH_MAX) {
        LOG_ERR("Invalid wpa_supplicant control socket path");
        return NULL;
    }

    if (period_ms < SCAN_PERIOD_MS_MIN || period_ms > SCAN_PERIOD_MS_MAX) {
        LOG_ERR("Scan period %u ms out of range [%u, %u]",
                period_ms, SCAN_PERIOD_MS_MIN, SCAN_PERIOD_MS_MAX);
        return NULL;
    }

    LOG_INF("Initializing Wi-Fi scanner (ctrl_path=%s, period=%u ms)",
            ctrl_path, period_ms);

    /*
     * Allocate the scanner context.
     *
     * Note: This allocation happens once during initialization (not in a
     * real-time path), so malloc() is acceptable here. In the scan loop
     * itself, we use only fixed-size stack/static buffers.
     */
    scanner = (wifi_scanner_t *)calloc(1, sizeof(wifi_scanner_t));
    
    if (!scanner) {
        LOG_ERR("Failed to allocate scanner context");
        return NULL;
    }

    snprintf(scanner->ctrl_path, sizeof(scanner->ctrl_path), "%s", ctrl_path);
    scanner->shared_buffer = shared_buffer;
    scanner->buffer_mutex  = buffer_mutex;
    scanner->buffer_cond   = buffer_cond;
    scanner->period_ms     = period_ms;
    scanner->running       = 1;

    scanner->ctrl_conn = wpa_ctrl_open(scanner->ctrl_path);
    if (!scanner->ctrl_conn) {
        /*
         * Common causes on the QNX image:
         *   ENOENT -- wrong interface name (default bcm0; see -i), or
         *             wpa_supplicant isn't running on that interface.
         *   EACCES -- not running as root; the socket is root-only.
         */
        LOG_ERR("wpa_ctrl_open(%s) failed for control connection: %s",
                scanner->ctrl_path, strerror(errno));
        free(scanner);
        return NULL;
    }

    scanner->monitor_conn = wpa_ctrl_open(scanner->ctrl_path);
    if (!scanner->monitor_conn) {
        LOG_ERR("wpa_ctrl_open failed for monitor connection: %s",
                strerror(errno));
        wpa_ctrl_close(scanner->ctrl_conn);
        free(scanner);
        return NULL;
    }

    if (wpa_ctrl_attach(scanner->monitor_conn) != 0) {
        LOG_ERR("wpa_ctrl_attach failed");
        wpa_ctrl_close(scanner->monitor_conn);
        wpa_ctrl_close(scanner->ctrl_conn);
        free(scanner);
        return NULL;
    }

    /*
     * Probe wpa_supplicant state to catch misconfiguration early.
     * A healthy interface shows wpa_state=DISCONNECTED (or INACTIVE).
     * If the interface is down or the driver isn't loaded, this will
     * show an error state that makes the problem obvious in the log.
     */
    {
        char status_reply[WPA_REPLY_BUF_SIZE];
        size_t status_len = sizeof(status_reply) - 1;

        if (send_command(scanner, "STATUS",
                             status_reply, &status_len) == 0) {
            LOG_INF("wpa_supplicant STATUS at init:\n%s", status_reply);
        } else {
            LOG_WRN("Could not query wpa_supplicant STATUS at init");
        }
    }

    LOG_INF("Wi-Fi scanner initialized successfully");
    return scanner;
}

int wifi_scanner_set_wake_tolerance(wifi_scanner_t *scanner, uint32_t tolerance_ns)
{
    if (!scanner || tolerance_ns > WAKE_TOLERANCE_NS_MAX) {
        return -1;
    }
#ifndef __QNX__
    if (tolerance_ns > 0) {
        LOG_WRN("High-resolution wake timer is QNX-only, using clock_nanosleep");
        tolerance_ns = 0;
    }
#endif
    scanner->wake_tolerance_ns = tolerance_ns;
    return 0;
}

int wifi_scanner_get_country(wifi_scanner_t *scanner, char *out, size_t out_len)
{
    char   reply[64];
    size_t reply_len = sizeof(reply) - 1;

    if (!scanner || !out || out_len < 3) {
        return -1;
    }
    if (send_command(scanner, "GET country",
                         reply, &reply_len) != 0) {
        return -1;
    }

    /* Reply is e.g. "CA" (possibly newline-terminated) or "FAIL". */
    if (reply_len < 2 || strncmp(reply, "FAIL", 4) == 0 ||
        reply[0] == '\0' || reply[0] == '\n') {
        return -1;
    }
    out[0] = reply[0];
    out[1] = reply[1];
    out[2] = '\0';
    return 0;
}

/** Caller holds the buffer mutex. @p failure NULL: a scan with results. */
static void publish_locked(wifi_scanner_t *scanner, const struct timespec *now,
                           const char *failure)
{
    scan_buffer_t *b = scanner->shared_buffer;

    b->timestamp_ns = (uint64_t)now->tv_sec * 1000000000ULL + (uint64_t)now->tv_nsec;
    b->cycle        = scanner->cycles + scanner->overruns;
    b->skipped      = scanner->unpublished_skips;
    b->overruns     = scanner->overruns;
    b->failure      = failure;
    scanner->unpublished_skips = 0;
    pthread_cond_signal(scanner->buffer_cond);
}

void *wifi_scanner_run(void *arg)
{
    wifi_scanner_t *scanner = (wifi_scanner_t *)arg;
    char reply[WPA_REPLY_BUF_SIZE];
    size_t reply_len;
    struct timespec next;   /* absolute start time of the current slot */
    struct timespec scan_start = { 0, 0 };
    struct timespec scan_done = { 0, 0 };
    int truncated;

    {
        struct timespec res = { 0, 0 };

        clock_getres(CLOCK_MONOTONIC, &res);
        LOG_INF("Scanner thread started (fixed-rate, period=%u ms)",
                scanner->period_ms);
        if (scanner->wake_tolerance_ns > 0) {
            LOG_INF("Wake timer: high-resolution, tolerance=%u ns (system tick %ld ns)",
                    scanner->wake_tolerance_ns, res.tv_nsec);
        } else {
            LOG_INF("Wake timer: tick-aligned clock_nanosleep (system tick %ld ns)",
                    res.tv_nsec);
        }
    }

    /* Slot 0 starts now; slot N starts at exactly next + N * period. */
    clock_gettime(CLOCK_MONOTONIC, &next);

    while (scanner->running) {
        const char *failure = NULL;

        if (drain_pending_events(scanner) != 0) {
            LOG_ERR("Monitor connection broken and re-attach failed, "
                    "retrying next cycle");
            failure = FAIL_MONITOR;
            goto sleep;
        }

        reply_len = sizeof(reply) - 1;
        clock_gettime(CLOCK_MONOTONIC, &scan_start);

        if (send_command(scanner, "SCAN", reply, &reply_len) != 0) {
            LOG_ERR("Failed to trigger scan, retrying after interval");
            failure = FAIL_SCAN_REQUEST;
            goto sleep;
        }

        if (strncmp(reply, "OK", 2) == 0) {
            LOG_DBG("SCAN accepted");
        } else if (strstr(reply, "FAIL-BUSY")) {
            LOG_DBG("SCAN busy -- previous scan still in progress, waiting for results");
        } else {
            LOG_WRN("Unexpected SCAN response: %s", reply);
            failure = FAIL_SCAN_REFUSED;
            goto sleep;
        }
        
        failure = wait_for_scan_complete(scanner);
        if (failure) {
            LOG_WRN("Scan completion wait failed: %s", failure);
            goto sleep;
        }
        clock_gettime(CLOCK_MONOTONIC, &scan_done);

        reply_len = sizeof(reply) - 1;
        if (send_command(scanner, "SCAN_RESULTS", reply, &reply_len) != 0) {
            LOG_ERR("Failed to retrieve scan results");
            failure = FAIL_RESULTS;
            goto sleep;
        }
        if (strncmp(reply, "FAIL", 4) == 0) {
            LOG_ERR("SCAN_RESULTS refused: %s", reply);
            failure = FAIL_RESULTS;
            goto sleep;
        }

        truncated = reply_len >= WPA_REPLY_TRUNC_THRESHOLD;
        if (truncated) {
            LOG_WRN("SCAN_RESULTS reply is %zu bytes, near wpa_supplicant's "
                    "4096-byte cap -- the AP list is probably truncated",
                    reply_len);
        }

        {
            /* Parse outside the lock, publish under it. */
            size_t          count = scan_parse_results(reply, scanner->staging,
                                                       MAX_SCAN_RESULTS);
            struct timespec now;
            link_info_t     link;

            clock_gettime(CLOCK_MONOTONIC, &now);
            /* Parsed rows are in staging now, so reply is free again. */
            query_link(scanner, reply, &link);

            pthread_mutex_lock(scanner->buffer_mutex);
            memcpy(scanner->shared_buffer->entries, scanner->staging,
                   count * sizeof(scanner->staging[0]));
            scanner->shared_buffer->count     = count;
            scanner->shared_buffer->scan_ms   =
                (uint32_t)(ts_diff_ns(&scan_done, &scan_start) / 1000000);
            scanner->shared_buffer->truncated = truncated;
            scanner->shared_buffer->link      = link;
            publish_locked(scanner, &now, NULL);
            pthread_mutex_unlock(scanner->buffer_mutex);

            LOG_INF("Scan complete: %zu APs found", count);
        }
        
        sleep:
        if (failure) {
            struct timespec now;

            clock_gettime(CLOCK_MONOTONIC, &now);
            pthread_mutex_lock(scanner->buffer_mutex);
            scanner->shared_buffer->count     = 0;
            scanner->shared_buffer->scan_ms   = 0;
            scanner->shared_buffer->truncated = 0;
            memset(&scanner->shared_buffer->link, 0, sizeof(scanner->shared_buffer->link));
            publish_locked(scanner, &now, failure);
            pthread_mutex_unlock(scanner->buffer_mutex);
        }
        {
            struct timespec now;
            uint32_t        skipped = 0;
            int             rc;
            int64_t         lateness_ns;

            /* Next slot on the fixed grid; schedule_advance() skips whole
               slots after an overrun. */
            scanner->cycles++;

            clock_gettime(CLOCK_MONOTONIC, &now);
            skipped = schedule_advance(&next, &now, scanner->period_ms);
            if (skipped > 0) {
                scanner->overruns += skipped;
                scanner->unpublished_skips += skipped;
                LOG_WRN("Scan cycle overran its %u ms period: skipped %u slot(s) "
                        "(%llu overrun(s) total)", scanner->period_ms, skipped,
                        (unsigned long long)scanner->overruns);
            }

            do {
                rc = sleep_until(&next, scanner->wake_tolerance_ns);
            } while (rc == EINTR && scanner->running);
            if (rc != 0 && rc != EINTR) {
                LOG_ERR("Schedule sleep failed: %s -- falling back to "
                        "tick-aligned clock_nanosleep", strerror(rc));
                scanner->wake_tolerance_ns = 0;
                (void)sleep_until(&next, 0);
            }

            clock_gettime(CLOCK_MONOTONIC, &now);
            lateness_ns = ts_diff_ns(&now, &next);
            if (lateness_ns > scanner->max_lateness_ns) {
                scanner->max_lateness_ns = lateness_ns;
            }
            /* Machine-readable for scripts/analyze-timing.py. */
            LOG_DBG("Wake lateness: %lld us", (long long)(lateness_ns / 1000));
        }
    }

    LOG_INF("Scanner thread exiting");
    return NULL;
}

void wifi_scanner_shutdown(wifi_scanner_t *scanner)
{
    if (!scanner) {
        return;
    }

    LOG_INF("Shutting down Wi-Fi scanner (cycles=%llu, skipped slots=%llu, "
            "max wake lateness=%lld us)",
            (unsigned long long)scanner->cycles,
            (unsigned long long)scanner->overruns,
            (long long)(scanner->max_lateness_ns / 1000));

    scanner->running = 0;

    if (scanner->monitor_conn) {
        wpa_ctrl_detach(scanner->monitor_conn);
        wpa_ctrl_close(scanner->monitor_conn);
        scanner->monitor_conn = NULL;
    }
    if (scanner->ctrl_conn) {
        wpa_ctrl_close(scanner->ctrl_conn);
        scanner->ctrl_conn = NULL;
    }
    free(scanner);
    LOG_INF("Wi-Fi scanner shut down");
}
