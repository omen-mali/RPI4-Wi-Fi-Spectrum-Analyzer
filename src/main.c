/**
 * @file main.c
 * @brief Application entry point for the Wi-Fi Spectrum Analyzer.
 *
 * Orchestrates initialization of all modules, creates the shared data
 * structures, spawns real-time threads, and handles clean shutdown on
 * SIGINT/SIGTERM.
 *
 * =========================================================================
 * STARTUP SEQUENCE
 * =========================================================================
 *
 *   1. Block signals in the main thread (so child threads inherit the mask).
 *   2. Initialize the logger.
 *   3. (QNX-specific) Request elevated privileges via procmgr_ability().
 *   4. Initialize the shared scan buffer, mutex (with PRIO_INHERIT), and
 *      condition variable.
 *   5. Initialize the Wi-Fi scanner module.
 *   6. Initialize the channel analyzer module.
 *   7. Spawn the scanner thread (SCHED_FIFO, high priority).
 *   8. Spawn the analyzer thread (SCHED_RR, lower priority).
 *   9. Wait for a termination signal (SIGINT or SIGTERM) using sigwait().
 *  10. Cancel and join both threads.
 *  11. Shut down modules and clean up.
 *
 * =========================================================================
 * SIGNAL HANDLING BEST PRACTICES
 * =========================================================================
 *
 * On QNX (and POSIX in general), the recommended approach for signal
 * handling in multi-threaded applications is:
 *
 *   - Block all signals in all threads (threads inherit the mask from
 *     the thread that created them).
 *   - Dedicate one thread (here, the main thread) to call sigwait(),
 *     which synchronously waits for a signal.
 *   - This avoids the many pitfalls of async signal handlers (limited
 *     set of async-signal-safe functions, reentrancy issues, etc.).
 *
 * =========================================================================
 */

#include "config.h"
#include "events.h"
#include "logger.h"
#include "wifi_scanner.h"
#include "channel_analyzer.h"
#include "thread_manager.h"
#include "regdomain.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <signal.h>
#include <pthread.h>
#include <sched.h>
#include <time.h>
#include <errno.h>
#include <stdatomic.h>
#include <unistd.h>

/*
 * QNX-specific header for process manager abilities (privilege escalation).
 * Only included when building for QNX.
 */
#ifdef __QNX__
#include <sys/procmgr.h>
#endif

/* =========================================================================
 * Shared State
 * ========================================================================= */

/** Shared scan results buffer (written by scanner, read by analyzer). */
static scan_buffer_t   shared_scan_buffer;

/** Mutex protecting the shared scan buffer (PTHREAD_PRIO_INHERIT). */
static pthread_mutex_t scan_buffer_mutex;

/** Condition variable signaled when new scan data is available. */
static pthread_cond_t  scan_buffer_cond;

/* =========================================================================
 * Internal: Initialize Shared Resources
 * ========================================================================= */

/**
 * @brief Initialize the shared scan buffer, mutex, and condition variable.
 *
 * The mutex is created with PTHREAD_PRIO_INHERIT to prevent priority
 * inversion between the scanner (high priority) and analyzer (low priority)
 * threads.
 *
 * @return 0 on success, -1 on failure.
 */
static int init_shared_resources(void)
{
    pthread_mutexattr_t mutex_attr;
    int rc;

    /* Zero-initialize the scan buffer. */
    memset(&shared_scan_buffer, 0, sizeof(shared_scan_buffer));

    /* Create the mutex with priority inheritance protocol. */
    rc = pthread_mutexattr_init(&mutex_attr);
    if (rc != 0) {
        LOG_ERR("mutexattr_init failed: %s", strerror(rc));
        return -1;
    }

    rc = pthread_mutexattr_setprotocol(&mutex_attr, PTHREAD_PRIO_INHERIT);
    if (rc != 0) {
        LOG_ERR("mutexattr_setprotocol(PRIO_INHERIT) failed: %s",
                strerror(rc));
        pthread_mutexattr_destroy(&mutex_attr);
        return -1;
    }

    rc = pthread_mutex_init(&scan_buffer_mutex, &mutex_attr);
    pthread_mutexattr_destroy(&mutex_attr);
    if (rc != 0) {
        LOG_ERR("mutex_init for scan buffer failed: %s", strerror(rc));
        return -1;
    }

    /* Create the condition variable (default attributes are fine). */
    rc = pthread_cond_init(&scan_buffer_cond, NULL);
    if (rc != 0) {
        LOG_ERR("cond_init for scan buffer failed: %s", strerror(rc));
        pthread_mutex_destroy(&scan_buffer_mutex);
        return -1;
    }

    return 0;
}

/**
 * @brief Destroy the shared mutex and condition variable.
 */
static void cleanup_shared_resources(void)
{
    pthread_cond_destroy(&scan_buffer_cond);
    pthread_mutex_destroy(&scan_buffer_mutex);
}

/* =========================================================================
 * Internal: QNX Privilege Setup
 * ========================================================================= */

/**
 * @brief Request elevated privileges needed for real-time operation.
 *
 * On QNX, unprivileged processes have a priority ceiling (typically 63).
 * To use higher priorities, the process must have PROCMGR_AID_PRIORITY.
 * Similarly, certain I/O operations may require PROCMGR_AID_IO.
 *
 * Best practice: Request only the abilities you actually need, and drop
 * them after thread creation if they're no longer required.
 *
 * @return 0 on success, -1 on failure.
 */
static int setup_qnx_privileges(void)
{
#ifdef __QNX__
    LOG_INF("QNX privilege setup");

    if (procmgr_ability(0, PROCMGR_ADN_ROOT | PROCMGR_AOP_ALLOW | PROCMGR_AID_PRIORITY, 
        PROCMGR_AID_EOL) != 0) {
            LOG_WRN("procmgr_ability(PRIORITY) failed: %s -- "
                "thread priorities may be capped", strerror(errno));
    } else {
        LOG_INF("QNX privilege setup (PRIORITY) successful");
    }

    if (procmgr_ability(0, PROCMGR_ADN_ROOT | PROCMGR_AOP_ALLOW | PROCMGR_AID_IO, 
        PROCMGR_AID_EOL) != 0) {
            LOG_WRN("procmgr_ability(IO) failed: %s -- "
                "direct I/O access may be capped", strerror(errno));
    } else {
        LOG_INF("QNX privilege setup (IO) successful");
    }
#else
    LOG_INF("Not running on QNX -- skipping privilege setup");
#endif
    return 0;
}

/* =========================================================================
 * Internal: Signal Handling Setup
 * ========================================================================= */

/**
 * @brief Block SIGINT and SIGTERM in the calling thread.
 *
 * Since threads inherit the signal mask from their creator, calling this
 * before pthread_create() ensures the child threads also have these
 * signals blocked. Only the main thread will handle them via sigwait().
 *
 * @param[out] wait_set  Filled with the set of signals to wait for.
 * @return 0 on success, -1 on failure.
 */
static int block_termination_signals(sigset_t *wait_set)
{
    sigemptyset(wait_set);
    sigaddset(wait_set, SIGINT);
    sigaddset(wait_set, SIGTERM);

    if (pthread_sigmask(SIG_BLOCK, wait_set, NULL) != 0) {
        LOG_ERR("pthread_sigmask failed: %s", strerror(errno));
        return -1;
    }

    /* A shell script's background job starts with SIGINT ignored, and
       sigwait() never returns an ignored signal. Blocked first, so the
       default action can't run. */
    signal(SIGINT, SIG_DFL);
    signal(SIGTERM, SIG_DFL);

    return 0;
}

/* =========================================================================
 * Internal: Command-Line Parsing
 * ========================================================================= */

static void print_usage(const char *prog)
{
    fprintf(stderr,
            "Wi-Fi Spectrum Analyzer v" APP_VERSION "\n"
            "Usage: %s [-i <interface>] [-c <country>] [-p <period_ms>] [-T <tolerance_ns>] [-j|-J]\n"
            "  -i <interface>  Wi-Fi interface whose wpa_supplicant control socket\n"
            "                  to use (default: %s -> %s/%s)\n"
            "  -c <country>    ISO 3166-1 alpha-2 regulatory domain used to pick\n"
            "                  legal channels (default: %s; built in: CA, US, 00=world)\n"
            "  -p <period_ms>  Fixed scan period, SCAN to SCAN (default: %u;\n"
            "                  range %u..%u)\n"
            "  -T <tol_ns>     Wake timer: 0 = tick-aligned clock_nanosleep (default),\n"
            "                  1..%u = QNX high-resolution timer with that tolerance\n"
            "  -j              Write JSON events to stdout (docs/JSON-OUTPUT.md), and\n"
            "                  exit with an error if they can't be written\n"
            "  -J              As -j, but warn and keep scanning without them\n"
            "  -h              Show this help\n",
            prog, WIFI_IFACE_DEFAULT, WPA_CTRL_DIR, WIFI_IFACE_DEFAULT,
            WIFI_COUNTRY_DEFAULT, SCAN_PERIOD_MS, SCAN_PERIOD_MS_MIN,
            SCAN_PERIOD_MS_MAX, WAKE_TOLERANCE_NS_MAX);
}

/**
 * @brief Parse argv: build the control socket path and pick the country.
 *
 * @param[out] ctrl_path      Receives "<WPA_CTRL_DIR>/<iface>".
 * @param      ctrl_path_len  Size of ctrl_path.
 * @param[out] country        Receives the -c value (or the default).
 * @param[out] period_ms      Receives the -p value (or SCAN_PERIOD_MS).
 * @param[out] tolerance_ns   Receives the -T value (or WAKE_TOLERANCE_NS_DEFAULT).
 * @param[out] iface_out      Receives the -i value (or WIFI_IFACE_DEFAULT).
 * @param[out] json_out       Receives 1 with -j, 2 with -J, else 0.
 * @return 0 to continue, 1 if help was printed, -1 on invalid arguments.
 */
static int parse_args(int argc, char *argv[], char *ctrl_path, size_t ctrl_path_len,
                      const char **country, uint32_t *period_ms,
                      uint32_t *tolerance_ns, const char **iface_out, int *json_out)
{
    const char *iface = WIFI_IFACE_DEFAULT;
    int opt;
    int n;

    *country   = WIFI_COUNTRY_DEFAULT;
    *period_ms = SCAN_PERIOD_MS;
    *tolerance_ns = WAKE_TOLERANCE_NS_DEFAULT;
    *json_out  = 0;

    while ((opt = getopt(argc, argv, "i:c:p:T:jJh")) != -1) {
        switch (opt) {
        case 'i':
            iface = optarg;
            break;
        case 'c':
            if (!regdomain_code_is_valid(optarg)) {
                fprintf(stderr, "Invalid country code '%s' (expected e.g. CA, US, 00)\n",
                        optarg);
                return -1;
            }
            *country = optarg;
            break;
        case 'p': {
            char *end;
            unsigned long v;

            errno = 0;
            v = strtoul(optarg, &end, 10);
            if (errno != 0 || end == optarg || *end != '\0' ||
                v < SCAN_PERIOD_MS_MIN || v > SCAN_PERIOD_MS_MAX) {
                fprintf(stderr, "Invalid period '%s' (expected %u..%u ms)\n",
                        optarg, SCAN_PERIOD_MS_MIN, SCAN_PERIOD_MS_MAX);
                return -1;
            }
            *period_ms = (uint32_t)v;
            break;
        }
        case 'T': {
            char *end;
            unsigned long v;

            errno = 0;
            v = strtoul(optarg, &end, 10);
            if (errno != 0 || end == optarg || *end != '\0' ||
                v > WAKE_TOLERANCE_NS_MAX) {
                fprintf(stderr, "Invalid tolerance '%s' (expected 0..%u ns)\n",
                        optarg, WAKE_TOLERANCE_NS_MAX);
                return -1;
            }
            *tolerance_ns = (uint32_t)v;
            break;
        }
        case 'j':
            *json_out = 1;
            break;
        case 'J':
            *json_out = 2;
            break;
        case 'h':
            print_usage(argv[0]);
            return 1;
        default:
            print_usage(argv[0]);
            return -1;
        }
    }

    if (iface[0] == '\0' || strlen(iface) >= WIFI_IFACE_NAME_MAX ||
        strchr(iface, '/') != NULL) {
        fprintf(stderr, "Invalid interface name '%s'\n", iface);
        return -1;
    }

    n = snprintf(ctrl_path, ctrl_path_len, "%s/%s", WPA_CTRL_DIR, iface);
    if (n < 0 || (size_t)n >= ctrl_path_len) {
        fprintf(stderr, "Control socket path too long\n");
        return -1;
    }

    *iface_out = iface;
    return 0;
}

static atomic_int shutting_down;
static atomic_int events_failed;

/** -J's output failed. The logger has already turned events off, for good. */
static void on_optional_events_closed(int err)
{
    LOG_WRN("Event output failed (%s), continuing without JSON output", strerror(err));
}

/**
 * @brief -j's output failed: stop as if signalled.
 *
 * Runs on the logger's writer thread. SIGTERM is blocked everywhere and
 * collected by main's sigwait(), so this becomes the usual clean shutdown.
 * A closed reader (EPIPE) is a normal way to stop, any other error a
 * failed run, even while shutting down: the last events are lost.
 */
static void on_events_closed(int err)
{
    if (err == EPIPE) {
        if (atomic_load(&shutting_down)) {
            return;
        }
        LOG_WRN("Event output closed, stopping");
    } else {
        LOG_ERR("Event output failed (%s), exiting with a failure status", strerror(err));
        atomic_store(&events_failed, 1);
    }
    kill(getpid(), SIGTERM);
}

/* =========================================================================
 * main()
 * ========================================================================= */

int main(int argc, char *argv[])
{
    sigset_t          wait_set;
    int               caught_signal;
    wifi_scanner_t    *scanner   = NULL;
    channel_analyzer_t *analyzer = NULL;
    managed_thread_t  scanner_thread;
    managed_thread_t  analyzer_thread;
    int               exit_code = EXIT_SUCCESS;
    char              ctrl_path[WPA_CTRL_PATH_MAX];
    const char        *country = NULL;
    uint32_t          period_ms = SCAN_PERIOD_MS;
    uint32_t          tolerance_ns = WAKE_TOLERANCE_NS_DEFAULT;
    const regdomain_t *regdomain;
    int               country_known;
    const char        *iface = WIFI_IFACE_DEFAULT;
    int               json = 0;

    /* ----- Step 0: Parse command line ----- */
    switch (parse_args(argc, argv, ctrl_path, sizeof(ctrl_path), &country, &period_ms,
                       &tolerance_ns, &iface, &json)) {
    case 0:  break;
    case 1:  return EXIT_SUCCESS;
    default: return EXIT_FAILURE;
    }
    regdomain = regdomain_lookup(country, &country_known);

    /* ----- Step 1: Block signals before creating any threads ----- */
    if (block_termination_signals(&wait_set) != 0) {
        fprintf(stderr, "Fatal: failed to block signals\n");
        return EXIT_FAILURE;
    }
    if (json) {
        /* A closed reader then fails a write (EPIPE) instead of killing a
           root process mid-cycle, and the handler decides what happens. */
        signal(SIGPIPE, SIG_IGN);
    }

    /* ----- Step 2: Initialize the logger ----- */
    if (logger_init() != 0) {
        fprintf(stderr, "Fatal: failed to initialize logger\n");
        return EXIT_FAILURE;
    }

    LOG_INF("=== Wi-Fi Spectrum Analyzer v%s starting ===", APP_VERSION);

    if (json && logger_events_enable(stdout, json == 1 ? on_events_closed
                                                       : on_optional_events_closed) != 0) {
        if (json == 1) {
            LOG_ERR("JSON events unavailable: logger writer not running (-J keeps scanning)");
            exit_code = EXIT_FAILURE;
            goto cleanup_logger;
        }
        LOG_WRN("JSON events unavailable: logger writer not running");
    }

    /* ----- Step 3: QNX-specific privilege setup ----- */
    if (setup_qnx_privileges() != 0) {
        LOG_ERR("Privilege setup failed");
        exit_code = EXIT_FAILURE;
        goto cleanup_logger;
    }

    /* ----- Step 4: Initialize shared resources ----- */
    if (init_shared_resources() != 0) {
        LOG_ERR("Failed to initialize shared resources");
        exit_code = EXIT_FAILURE;
        goto cleanup_logger;
    }

    /* ----- Step 5: Initialize Wi-Fi scanner module ----- */
    scanner = wifi_scanner_init(ctrl_path,
                                period_ms,
                                &shared_scan_buffer,
                                &scan_buffer_mutex,
                                &scan_buffer_cond);
    if (!scanner) {
        LOG_ERR("Failed to initialize Wi-Fi scanner");
        exit_code = EXIT_FAILURE;
        goto cleanup_shared;
    }

    if (wifi_scanner_set_wake_tolerance(scanner, tolerance_ns) != 0) {
        LOG_ERR("Invalid wake tolerance %u ns", tolerance_ns);
        exit_code = EXIT_FAILURE;
        goto cleanup_scanner;
    }

    /* ----- Step 5b: Regulatory domain sanity check ----- */
    if (!country_known) {
        LOG_WRN("No built-in channel table for country '%s'; using the "
                "conservative world domain (00)", country);
    }
    {
        char radio_cc[3];
        int  radio_known = wifi_scanner_get_country(scanner, radio_cc, sizeof(radio_cc)) == 0;

        if (!radio_known) {
            LOG_WRN("wpa_supplicant has no country set -- the radio uses the "
                    "world domain (passive on many 5 GHz channels). Add "
                    "'country=%s' to /boot/wpa_supplicant.conf and reboot.",
                    country);
        } else if (strncasecmp(radio_cc, country, 2) != 0) {
            LOG_WRN("Country mismatch: wpa_supplicant=%s, analyzer=%s. "
                    "Recommendations follow %s.",
                    radio_cc, country, regdomain_code(regdomain));
        } else {
            LOG_INF("Regulatory domain: %s (matches wpa_supplicant)",
                    regdomain_code(regdomain));
        }
        events_start(iface, regdomain_code(regdomain), radio_known ? radio_cc : NULL,
                     period_ms, tolerance_ns);
    }

    /* ----- Step 6: Initialize channel analyzer module ----- */
    analyzer = channel_analyzer_init(regdomain,
                                     &shared_scan_buffer,
                                     &scan_buffer_mutex,
                                     &scan_buffer_cond);
    if (!analyzer) {
        LOG_ERR("Failed to initialize channel analyzer");
        exit_code = EXIT_FAILURE;
        goto cleanup_scanner;
    }

    /* ----- Step 7: Spawn the scanner thread ----- */
    {
        thread_config_t scanner_cfg = {
            .name         = "wifi_scanner",
            .entry_func   = wifi_scanner_run,
            .entry_arg    = scanner,
            .sched_policy = SCHED_FIFO,
            .priority     = SCANNER_THREAD_PRIORITY,
            .stack_size   = SCANNER_STACK_SIZE,
        };

        if (thread_manager_create(&scanner_thread, &scanner_cfg) != 0) {
            LOG_ERR("Failed to create scanner thread");
            exit_code = EXIT_FAILURE;
            goto cleanup_analyzer;
        }
    }

    /* ----- Step 8: Spawn the analyzer thread ----- */
    {
        thread_config_t analyzer_cfg = {
            .name         = "channel_analyzer",
            .entry_func   = channel_analyzer_run,
            .entry_arg    = analyzer,
            .sched_policy = SCHED_RR,
            .priority     = ANALYZER_THREAD_PRIORITY,
            .stack_size   = ANALYZER_STACK_SIZE,
        };

        if (thread_manager_create(&analyzer_thread, &analyzer_cfg) != 0) {
            LOG_ERR("Failed to create analyzer thread");
            /* Cancel the already-running scanner thread before exiting. */
            thread_manager_cancel_and_join(&scanner_thread);
            exit_code = EXIT_FAILURE;
            goto cleanup_analyzer;
        }
    }

    /* ----- Step 9: Wait for termination signal ----- */
    LOG_INF("Application running. Press Ctrl+C or send SIGTERM to stop.");

    /*
     * sigwait() blocks until one of the signals in wait_set is delivered.
     * This is the recommended POSIX pattern for multi-threaded signal
     * handling -- synchronous, safe, no async-signal-safety concerns.
     */
    if (sigwait(&wait_set, &caught_signal) != 0) {
        LOG_ERR("sigwait failed: %s", strerror(errno));
    } else {
        LOG_INF("Caught signal %d (%s), shutting down...",
                caught_signal,
                caught_signal == SIGINT ? "SIGINT" : "SIGTERM");
    }
    atomic_store(&shutting_down, 1);

    /* ----- Step 10: Cancel and join threads ----- */
    LOG_INF("Stopping threads...");
    thread_manager_cancel_and_join(&scanner_thread);
    thread_manager_cancel_and_join(&analyzer_thread);

    /* ----- Step 11: Clean up modules ----- */
cleanup_analyzer:
    if (analyzer) {
        channel_analyzer_shutdown(analyzer);
    }
cleanup_scanner:
    if (scanner) {
        wifi_scanner_shutdown(scanner);
    }
cleanup_shared:
    cleanup_shared_resources();
cleanup_logger:
    if (atomic_load(&events_failed)) {
        exit_code = EXIT_FAILURE;
    }
    LOG_INF("=== Wi-Fi Spectrum Analyzer stopped (exit_code=%d) ===",
            exit_code);
    events_shutdown(exit_code);
    logger_shutdown();

    /* logger_shutdown() writes the last events, after the banner above. */
    return atomic_load(&events_failed) ? EXIT_FAILURE : exit_code;
}
