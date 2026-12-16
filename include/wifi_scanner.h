/**
 * @file wifi_scanner.h
 * @brief Scans through wpa_supplicant's control interface (libwpactrl).
 *
 * wpa_supplicant must be running with ctrl_interface set to WPA_CTRL_DIR
 * (config.h). Its sockets belong to root, so the process must run as root.
 */

#ifndef WIFI_SPECTRUM_SCANNER_H
#define WIFI_SPECTRUM_SCANNER_H

#include "config.h"
#include <pthread.h>

typedef struct wifi_scanner wifi_scanner_t;

/**
 * @brief Connect to wpa_supplicant.
 *
 * Opens two connections: one for requests, and one that only receives events
 * such as scan completion.
 *
 * @param ctrl_path      Control socket of the Wi-Fi interface. Copied, and must
 *                       be shorter than WPA_CTRL_PATH_MAX.
 * @param period_ms      SCAN_PERIOD_MS_MIN .. SCAN_PERIOD_MS_MAX.
 * @param shared_buffer  Receives each cycle, guarded by @p buffer_mutex.
 * @param buffer_cond    Signalled after each cycle.
 *
 * @return The scanner, or NULL on failure (logged).
 */
wifi_scanner_t *wifi_scanner_init(const char *ctrl_path,
                                  uint32_t period_ms,
                                  scan_buffer_t *shared_buffer,
                                  pthread_mutex_t *buffer_mutex,
                                  pthread_cond_t *buffer_cond);

/**
 * @brief Choose the wake-up timer (see WAKE_TOLERANCE_NS_DEFAULT in config.h).
 *
 * Call before starting the scanner thread.
 *
 * @return 0 on success, -1 if out of range.
 */
int wifi_scanner_set_wake_tolerance(wifi_scanner_t *scanner, uint32_t tolerance_ns);

/**
 * @brief Ask each AP's elements (`BSS <bssid>`) after the link query. Off by default.
 *
 * Callable from any thread at any time. A cycle reads the flag once, after its
 * link query, and a batch of requests already running finishes.
 * Each AP's width, centre and load are published in its scan_result_t::ies,
 * and stay unknown (zero) for those not asked or not answered.
 */
void wifi_scanner_set_width_queries(wifi_scanner_t *scanner, int on);

/**
 * @brief Query wpa_supplicant's configured regulatory country ("GET country").
 *
 * Call from the main thread before the scanner thread starts (it uses the
 * same control connection).
 *
 * @param out      Receives the two-letter code, NUL-terminated.
 * @param out_len  At least 3.
 * @return 0 on success, -1 if not set or the query failed.
 */
int wifi_scanner_get_country(wifi_scanner_t *scanner, char *out, size_t out_len);

/**
 * @brief Scanner thread entry point. @p arg is the wifi_scanner_t.
 *
 * Each period_ms slot publishes its results, or the reason a step failed.
 * Slots an overrun missed are skipped and counted.
 *
 * Stop it with pthread_cancel(). Every wait but the ones for the buffer and log
 * mutexes is a cancellation point, and the log mutex wait can be long in the
 * logger's synchronous fallback.
 */
void *wifi_scanner_run(void *arg);

/** Close the connections and free @p scanner. Join its thread first. */
void wifi_scanner_shutdown(wifi_scanner_t *scanner);

#endif /* WIFI_SPECTRUM_SCANNER_H */
