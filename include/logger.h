/**
 * @file logger.h
 * @brief Asynchronous logging, safe to call from real-time threads.
 *
 * A call formats and timestamps its line and copies it into a fixed ring. One
 * writer thread does all the output: log lines to stderr, and -j event lines to
 * their own sink. Callers never block on I/O.
 *
 * If the ring is full, the newest line is dropped and counted. Lines longer than
 * LOG_LINE_MAX are cut with "...".
 */

#ifndef WIFI_SPECTRUM_LOGGER_H
#define WIFI_SPECTRUM_LOGGER_H

#include "config.h"

#include <stdio.h>

/**
 * @brief Start the logger and its writer thread.
 *
 * Call once from the main thread before any other logger call, after blocking
 * signals (the writer inherits the mask). If the writer can't be started,
 * logging falls back to synchronous writes.
 *
 * @return 0, or -1 if the mutex or condvar couldn't be set up.
 */
int logger_init(void);

/**
 * @brief Write every queued message, then stop the logger.
 *
 * Call after joining every thread that might log.
 */
void logger_shutdown(void);

/**
 * @brief Log one line as "[TIMESTAMP] [LEVEL] [file:line] message".
 *
 * Use the LOG_* macros below. Lines below LOG_MIN_LEVEL are discarded.
 *
 * Doesn't block on I/O, only briefly on the ring mutex. Output order matches
 * call order, except that a line logged by a sink-error handler goes out at
 * once, ahead of the queue.
 */
void logger_log(log_level_t level, const char *file, int line,
                const char *fmt, ...)
    __attribute__((format(printf, 4, 5)));

/**
 * @brief Send events to @p sink, or stop sending them (NULL).
 *
 * Call once, after logger_init(). Events start off, and switching sinks while
 * events are queued isn't supported. Only the writer thread writes to the sink.
 *
 * If a write or flush fails, events turn off and @p on_sink_error, if not
 * NULL, is called once from the writer thread, outside the logger's lock,
 * with the failure's errno (EPIPE once a pipe's reader has gone).
 * For a pipe, ignore SIGPIPE first, or a closed reader kills the process
 * before the handler runs. The caller keeps ownership of @p sink and must
 * not close it before logger_shutdown().
 *
 * @return 0, or -1 if @p sink is set but the writer thread isn't running.
 */
int logger_events_enable(FILE *sink, void (*on_sink_error)(int err));

/** @return 1 while a sink is set and hasn't failed, else 0. */
int logger_events_enabled(void);

/**
 * @brief Queue one complete event line (without its newline).
 *
 * No-op while events are off. Never blocks on I/O. A line longer than
 * LOG_LINE_MAX - 1 bytes, or one that finds the ring full, is dropped and
 * counted. The count goes out as a "dropped" event just before the next
 * event that is queued, or once the ring runs empty.
 */
void logger_emit_event(const char *line, size_t len);

/* No named fmt, so LOG_ERR("literal") stays valid ISO C under -Wpedantic. */
#define LOG_DBG(...) \
    logger_log(LOG_DEBUG, __FILE__, __LINE__, __VA_ARGS__)

#define LOG_INF(...) \
    logger_log(LOG_INFO,  __FILE__, __LINE__, __VA_ARGS__)

#define LOG_WRN(...) \
    logger_log(LOG_WARN,  __FILE__, __LINE__, __VA_ARGS__)

#define LOG_ERR(...) \
    logger_log(LOG_ERROR, __FILE__, __LINE__, __VA_ARGS__)

#endif /* WIFI_SPECTRUM_LOGGER_H */
