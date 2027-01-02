/**
 * @file config.h
 * @brief Constants, tunables, and the data types the scanner and analyzer share.
 */

#ifndef WIFI_SPECTRUM_CONFIG_H
#define WIFI_SPECTRUM_CONFIG_H

#include <stdint.h>
#include <stddef.h>

/* =========================================================================
 * Build / Platform Guards
 * ========================================================================= */

/**
 * Set by CMake from project(VERSION ...). Builds that bypass CMake, such as
 * syntax checks, report "unknown".
 */
#ifndef APP_VERSION
#define APP_VERSION "unknown"
#endif

#ifndef __QNX__
    #warning "This project targets QNX Neutrino RTOS. Building on other platforms may require stubs."
#endif

/* =========================================================================
 * Wi-Fi Band and Channel Definitions
 * ========================================================================= */

typedef enum {
    BAND_2_4_GHZ = 0,  /**< 2.4 GHz ISM band (802.11b/g/n) (1-13) */
    BAND_5_GHZ   = 1,  /**< 5 GHz UNII band (802.11a/n/ac) (36-177) */
    BAND_DFS_GHZ = 2,  /**< 5 GHz DFS band (802.11a/n/ac) (52-144) */
    BAND_COUNT   = 3,
    BAND_UNKNOWN = 4   /**< a frequency that isn't a channel centre in channel_table.h */
} wifi_band_t;

#define MAX_CHANNELS_2_4GHZ    14
#define MAX_CHANNELS_5GHZ      28
#define MAX_CHANNELS_TOTAL     (MAX_CHANNELS_2_4GHZ + MAX_CHANNELS_5GHZ)

typedef struct {
    uint8_t  channel_number;
    uint16_t center_freq_mhz;
    wifi_band_t band;
} channel_info_t;

/* =========================================================================
 * Scan Result Structures
 * ========================================================================= */

#define MAX_SCAN_RESULTS  128

/** The IEEE 802.11 limit of 32 bytes, plus the NUL. */
#define MAX_SSID_LEN      33

/** "AA:BB:CC:DD:EE:FF" plus the NUL. */
#define BSSID_STR_LEN     18

/** What an AP's information elements say (ap_ies.h). 0 width and centre are unknown. */
typedef struct {
    uint16_t width_mhz;
    uint16_t center_mhz;
    uint8_t  has_load;          /**< A BSS Load element was read, so 0 stations and 0% are real */
    uint8_t  utilization_pct;
    uint16_t stations;
} ap_ies_t;

/** One AP from SCAN_RESULTS. */
typedef struct {
    char     bssid[BSSID_STR_LEN];
    char     ssid[MAX_SSID_LEN];    /**< wpa_supplicant's escaped text, empty if hidden */
    uint16_t freq_mhz;
    uint8_t  channel;               /**< From freq_mhz, 0 if unknown */
    int8_t   signal_dbm;
    wifi_band_t band;               /**< From freq_mhz */
    ap_ies_t ies;                   /**< Zero where unknown. The width may be an earlier scan's */
} scan_result_t;

/** The longest wpa_state, INTERFACE_DISABLED, needs 19 bytes. */
#define WPA_STATE_MAX     24

/** The AP the radio is associated with, from STATUS and SIGNAL_POLL. */
typedef struct {
    int      connected;                 /**< wpa_state COMPLETED and a bssid */
    char     wpa_state[WPA_STATE_MAX];
    char     bssid[BSSID_STR_LEN];
    char     ssid[MAX_SSID_LEN];        /**< wpa_supplicant's escaped text */
    uint16_t freq_mhz;
    int      has_signal;                /**< SIGNAL_POLL gave an RSSI */
    int16_t  rssi_dbm;
    uint16_t linkspeed_mbps;
} link_info_t;

/**
 * @brief One scan cycle's results, handed from the scanner to the analyzer.
 *
 * The shared copy must only be accessed under its mutex.
 */
typedef struct {
    scan_result_t entries[MAX_SCAN_RESULTS]; /**< The first count are valid */
    size_t        count;
    uint64_t      timestamp_ns;              /**< Scan completion time (CLOCK_MONOTONIC) */
    uint64_t      cycle;                     /**< Schedule slot this scan ran in */
    uint64_t      overruns;                  /**< Slots skipped since start */
    uint32_t      scan_ms;                   /**< SCAN request to results event */
    int           truncated;                 /**< The reply nearly filled the 4096-byte buffer */
    link_info_t   link;                      /**< Association when the scan finished */
    const char   *failure;                   /**< NULL, or why this cycle has no results (static text) */
} scan_buffer_t;

/* =========================================================================
 * Channel Analysis Structures
 * ========================================================================= */

/** Why a channel is held back from the recommendation. */
typedef enum {
    PICK_RULE_NONE       = 0,
    PICK_RULE_RADAR      = 1,   /**< A 5 GHz DFS channel, or one whose block holds one */
    PICK_RULE_NOT_1_6_11 = 2    /**< A 2.4 GHz channel other than 1, 6 and 11 */
} pick_rule_t;

#define WIDE_NONE (-1)

typedef struct {
    uint8_t  channel_number;
    uint16_t freq_mhz;
    wifi_band_t band;

    uint16_t ap_count;          /**< Entries on the channel, without the connected AP's router */
    int8_t   avg_signal_dbm;
    int8_t   max_signal_dbm;

    int32_t  score_tenths;      /**< Higher is better: what is ranked and printed */
    int32_t  wide_tenths;       /**< The block's lowest score at width_5ghz, WIDE_NONE when the
                                     channel can't host it. On 2.4 GHz the score */
    uint8_t  pick_rule;         /**< pick_rule_t */

    /** Radios in each group, and their weights' sum over SCORE_SPAN. */
    uint16_t same_radios, cover_radios, overlap_radios;
    uint32_t same_n, cover_n, overlap_n;
} channel_metric_t;

typedef struct {
    channel_metric_t channels[MAX_CHANNELS_TOTAL]; /**< The first channel_count are valid */
    size_t           channel_count;

    uint8_t best_channel_2_4ghz;  /**< 0: no candidate */
    uint8_t best_channel_5ghz;    /**< 0: no candidate */
    int32_t best_tenths_2_4ghz;
    int32_t best_tenths_5ghz;     /**< The 5 GHz pick's wide_tenths */

    uint16_t width_5ghz;          /**< The width the 5 GHz pick hosts: 20, 40, 80 or 160 */
    uint8_t  width_5ghz_assumed;  /**< The matched width wasn't read from the router's radio */
    uint8_t  radar_5ghz;          /**< Radar candidates could be picked */
    uint8_t  radar_channel_5ghz;  /**< The best radar candidate, 0: none */
    int32_t  radar_tenths_5ghz;
} analysis_result_t;

/* =========================================================================
 * Tunable Runtime Parameters
 * ========================================================================= */

/**
 * Scan period (-p): the time from one SCAN request to the next.
 *
 * Cycle N starts at t0 + N * period, so scan time and wpa_supplicant latency
 * don't change the rate or add drift. A cycle that runs past its deadline is
 * an overrun: the missed slots are skipped and the schedule stays in phase.
 *
 * A full 2.4 + 5 GHz scan takes about 5 s on the Pi 4's CYW43455, so leave
 * headroom.
 */
#define SCAN_PERIOD_MS          10000u
#define SCAN_PERIOD_MS_MIN       1000u
#define SCAN_PERIOD_MS_MAX     600000u

/**
 * Upper bound on waiting for CTRL-EVENT-SCAN-RESULTS after SCAN is accepted.
 */
#ifndef SCAN_COMPLETE_TIMEOUT_MS   /* the host tests build with a shorter one */
#define SCAN_COMPLETE_TIMEOUT_MS 30000
#endif

/**
 * No new `BSS` request starts once this long has passed since a cycle's first.
 * One slow reply can run past it.
 */
#ifndef WIDTH_QUERY_BUDGET_MS   /* the host tests build with a shorter one */
#define WIDTH_QUERY_BUDGET_MS 1000u
#endif

/**
 * Wake-up timer tolerance for the scan schedule (-T), in nanoseconds.
 *
 * 0: clock_nanosleep(TIMER_ABSTIME). QNX aligns its expiry to the system tick
 *    (1 ms, fixed at boot), so it wakes up to one tick late.
 * 1 .. WAKE_TOLERANCE_NS_MAX: QNX high-resolution timer, programmed for the
 *    deadline itself. Needs PROCMGR_AID_HIGH_RESOLUTION_TIMER, which root
 *    has. Ignored on other hosts.
 */
#define WAKE_TOLERANCE_NS_DEFAULT 0u
#define WAKE_TOLERANCE_NS_MAX     999999u

/** The directory and interface (-i) defaults match the QNX Quick Start image. */
#define WPA_CTRL_DIR          "/var/run/wpa_supplicant"
#define WIFI_IFACE_DEFAULT    "bcm0"

/** Max interface name length incl. NUL (matches IFNAMSIZ). */
#define WIFI_IFACE_NAME_MAX   16

/** Max control socket path length incl. NUL (sizeof(sockaddr_un.sun_path)). */
#define WPA_CTRL_PATH_MAX     104

/**
 * Regulatory domain (-c, ISO 3166-1 alpha-2) that limits which channels are
 * recommended. Keep it equal to "country=" in the target's
 * wpa_supplicant.conf, which limits the radio itself.
 */
#define WIFI_COUNTRY_DEFAULT  "CA"

/**
 * Thread priorities (QNX's range: docs/PLATFORM.md). The scanner does
 * time-critical I/O, while the analyzer only computes, so it runs lower.
 */
#define SCANNER_THREAD_PRIORITY   15
#define ANALYZER_THREAD_PRIORITY  10

/**
 * Thread stack sizes. The scanner keeps a 4 KB reply on its stack, the analyzer
 * a whole scan_buffer_t.
 */
#define SCANNER_STACK_SIZE   ((size_t)64 * 1024)
#define ANALYZER_STACK_SIZE  ((size_t)64 * 1024)

/* =========================================================================
 * Logging Configuration
 * ========================================================================= */

typedef enum {
    LOG_DEBUG = 0,
    LOG_INFO  = 1,
    LOG_WARN  = 2,
    LOG_ERROR = 3
} log_level_t;

#ifndef LOG_MIN_LEVEL   /* the host tests build one copy with LOG_WARN */
#define LOG_MIN_LEVEL  LOG_DEBUG
#endif

/**
 * The asynchronous logger's ring and writer thread (logger.c). The writer's
 * priority is above default user load (10), so the log keeps draining, and
 * below the scanner (15).
 */
#define LOG_RING_ENTRIES        1024  /* power of two, a full -j cycle plus DEBUG logs is ~220 */
#define LOG_LINE_MAX            512
#define LOGGER_WRITER_PRIORITY  11

/** Schema number carried by every -j event (docs/JSON-OUTPUT.md). */
#define EVENTS_SCHEMA           2

#endif /* WIFI_SPECTRUM_CONFIG_H */
