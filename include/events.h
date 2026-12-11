/**
 * @file events.h
 * @brief JSON event lines for -j (docs/JSON-OUTPUT.md).
 *
 * Each call formats one or more lines on the caller's stack and queues them
 * with logger_emit_event(), so it never blocks. Every function except
 * events_json_escape() returns at once while events are off.
 */

#ifndef WIFI_SPECTRUM_EVENTS_H
#define WIFI_SPECTRUM_EVENTS_H

#include "config.h"

#include <stddef.h>
#include <stdint.h>

/**
 * @brief JSON-escape @p src into @p dst, without the surrounding quotes.
 *
 * '"' and '\\' get a backslash, bytes below 0x20, 0x7f and bytes from 0x80
 * become \\u00XX. An escape that doesn't fit whole is left out.
 * @return The length written. @p dst is NUL-terminated unless @p dst_size is 0.
 */
size_t events_json_escape(char *dst, size_t dst_size, const char *src);

/** The run's settings. @p radio_country NULL: wpa_supplicant has none. */
void events_start(const char *iface, const char *country,
                  const char *radio_country, uint32_t period_ms,
                  uint32_t wake_tolerance_ns);

/**
 * One cycle: scan, an ap per entry, link, a channel per channel, analysis.
 * An overrun comes first if @p skipped slots aren't reported yet (0: none).
 */
void events_cycle(const scan_buffer_t *scan, uint32_t skipped,
                  const analysis_result_t *result);

/** A cycle with no results: its overrun, as above, then scan_failed. */
void events_scan_failed(const scan_buffer_t *scan, uint32_t skipped);

void events_shutdown(int exit_code);

#endif /* WIFI_SPECTRUM_EVENTS_H */
