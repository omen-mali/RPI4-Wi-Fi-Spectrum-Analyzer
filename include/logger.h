/**
 * @file logger.h
 * @brief Thread-safe logging utility API.
 *
 * Provides an asynchronous logging facility suitable for use from
 * real-time threads. A call formats the line (timestamped at call time) and
 * copies it into a fixed ring buffer. A dedicated writer thread
 * (LOGGER_WRITER_PRIORITY, SCHED_RR) does all output: log lines to stderr,
 * which on QNX can be redirected to a file or slogger2, and -j event lines to
 * their own sink. Callers never block on I/O.
 *
 * Best practices:
 *   - Always use these logging functions instead of raw printf/fprintf.
 *   - The ring mutex uses PTHREAD_PRIO_INHERIT and guards only a memcpy.
 *   - If the ring is full (LOG_RING_ENTRIES), the newest message is dropped
 *     and the drop count is logged. Size the ring for the worst burst.
 *   - Lines longer than LOG_LINE_MAX are truncated with "...".
 *   - In production, raise LOG_MIN_LEVEL to LOG_WARN or LOG_ERROR to
 *     reduce overhead in real-time paths.
 */

#ifndef WIFI_SPECTRUM_LOGGER_H
#define WIFI_SPECTRUM_LOGGER_H

#include "config.h"

#include <stdio.h>

/**
 * @brief Initialize the logging subsystem.
 *
 * Must be called once from the main thread before any other logger call,
 * after blocking signals (the writer thread inherits the signal mask).
 * Sets up the ring mutex (PTHREAD_PRIO_INHERIT) and starts the writer
 * thread. If the writer can't be started, logging falls back to
 * synchronous writes.
 *
 * @return 0 on success, -1 on failure (mutex/condvar init failed).
 */
int logger_init(void);

/**
 * @brief Shut down the logging subsystem.
 *
 * Stops the writer thread after it has written every queued message, then
 * destroys the mutex and condvar. Call during application cleanup after all
 * threads that might log have been joined.
 */
void logger_shutdown(void);

/**
 * @brief Log a message at the specified severity level.
 *
 * Messages below LOG_MIN_LEVEL (defined in config.h) are silently dropped.
 * The output format is:
 *   [TIMESTAMP] [LEVEL] [file:line] message
 *
 * This function is thread-safe and doesn't block on I/O (only briefly on the
 * ring mutex). Output order matches call order, except that a line logged by
 * a sink-error handler goes out at once, ahead of the queue.
 *
 * @param level   Severity level (LOG_DEBUG, LOG_INFO, LOG_WARN, LOG_ERROR).
 * @param file    Source file name (use __FILE__).
 * @param line    Source line number (use __LINE__).
 * @param fmt     printf-style format string.
 * @param ...     Format arguments.
 */
void logger_log(log_level_t level, const char *file, int line,
                const char *fmt, ...)
    __attribute__((format(printf, 4, 5)));

/**
 * @brief Send events to @p sink, or stop sending them (NULL).
 *
 * Call once, after logger_init(), which starts with events off; switching
 * sinks while events are queued isn't supported. Only the writer thread
 * writes to the sink.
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

/* -------------------------------------------------------------------------
 * Convenience macros
 * ------------------------------------------------------------------------- */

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
