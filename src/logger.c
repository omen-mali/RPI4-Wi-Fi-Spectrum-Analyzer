/**
 * @file logger.c
 * @brief The asynchronous logger's ring and writer thread (see logger.h).
 *
 * Callers format their line without a lock, then copy it into the ring under
 * the mutex. The writer does all I/O outside the mutex, so a slow sink (a log
 * file on the SD card, say) never holds up a caller. It flushes when the ring
 * runs empty.
 */

#include "logger.h"

#include <errno.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <time.h>
#include <pthread.h>
#include <sched.h>

#if (LOG_RING_ENTRIES & (LOG_RING_ENTRIES - 1)) != 0
#error "LOG_RING_ENTRIES must be a power of two"
#endif

/* =========================================================================
 * Internal State
 * ========================================================================= */

static pthread_mutex_t log_mutex;
static pthread_cond_t  log_cond;
static int             initialized = 0;

enum { STREAM_LOG = 0, STREAM_EVENT = 1 };

/* Slots [tail, head) are pending, and head - tail <= LOG_RING_ENTRIES. */
static char            ring[LOG_RING_ENTRIES][LOG_LINE_MAX];
static size_t          ring_len[LOG_RING_ENTRIES];
static unsigned char   ring_stream[LOG_RING_ENTRIES];
/* Events lost just before this event slot: reported ahead of it, so a gap
   shows inside the cycle it damaged. */
static unsigned long   ring_drops_before[LOG_RING_ENTRIES];
static unsigned long   head;
static unsigned long   tail;
static unsigned long   dropped;          /* log lines */
static unsigned long   events_dropped;   /* not yet attached to a slot */

static FILE           *events_sink;      /* NULL: events off */
static void          (*events_on_error)(int err);

static pthread_t       writer_thread;
static int             writer_running = 0;   /* 0 => synchronous fallback */
static int             stop_requested = 0;

static const char *level_names[] = {
    [LOG_DEBUG] = "DEBUG",
    [LOG_INFO]  = "INFO",
    [LOG_WARN]  = "WARN",
    [LOG_ERROR] = "ERROR",
};

/**
 * @brief Turn events off after a failed write to @p sink (lock not held).
 *
 * Calls the error handler once, outside the lock. A sink that was replaced
 * or turned off meanwhile is left alone.
 */
static void sink_failed(FILE *sink, int err)
{
    void (*handler)(int) = NULL;

    pthread_mutex_lock(&log_mutex);
    if (events_sink == sink) {
        events_sink = NULL;
        handler = events_on_error;
    }
    pthread_mutex_unlock(&log_mutex);

    if (handler) {
        handler(err);
    }
}

/** Caller must not hold log_mutex. @return 0, or -1 after a failure. */
static int sink_write(FILE *sink, const char *buf, size_t len)
{
    if (fwrite(buf, 1, len, sink) != len || ferror(sink)) {
        sink_failed(sink, errno);
        return -1;
    }
    return 0;
}

/** Caller must not hold log_mutex. */
static void sink_flush(FILE *sink)
{
    if (fflush(sink) != 0 || ferror(sink)) {
        sink_failed(sink, errno);
    }
}

/**
 * @brief Queue @p len bytes as one slot (log_mutex held).
 *
 * Adds the newline to an event. A log line already has one.
 * @return 0, or -1 if the ring is full.
 */
static int ring_push(int stream, const char *buf, size_t len,
                     unsigned long drops_before)
{
    unsigned long slot;

    if (head - tail >= LOG_RING_ENTRIES) {
        return -1;
    }
    slot = head & (LOG_RING_ENTRIES - 1);
    memcpy(ring[slot], buf, len);
    if (stream == STREAM_EVENT) {
        ring[slot][len++] = '\n';
    }
    ring_len[slot] = len;
    ring_stream[slot] = (unsigned char)stream;
    ring_drops_before[slot] = drops_before;
    head++;
    return 0;
}

static size_t format_dropped(char *buf, size_t size, unsigned long lost)
{
    int n = snprintf(buf, size, "{\"schema\":%d,\"type\":\"dropped\",\"count\":%lu}\n",
                     EVENTS_SCHEMA, lost);
    return (n < 0) ? 0 : ((size_t)n < size ? (size_t)n : size - 1);
}

static void *writer_main(void *arg)
{
    char          line[LOG_LINE_MAX];
    size_t        len;
    unsigned long lost;
    FILE         *sink;

    (void)arg;

    pthread_mutex_lock(&log_mutex);
    for (;;) {
        while (head == tail && dropped == 0 && events_dropped == 0 &&
               !stop_requested) {
            pthread_cond_wait(&log_cond, &log_mutex);
        }

        if (head != tail) {
            unsigned long slot = tail & (LOG_RING_ENTRIES - 1);
            int           event = ring_stream[slot] == STREAM_EVENT;

            lost = event ? ring_drops_before[slot] : 0;
            len = ring_len[slot];
            memcpy(line, ring[slot], len);
            tail++;
            sink = events_sink;

            pthread_mutex_unlock(&log_mutex);
            if (!event) {
                fwrite(line, 1, len, stderr);
            } else if (sink) {
                char   note[96];
                size_t note_len = 0;

                if (lost != 0) {
                    note_len = format_dropped(note, sizeof(note), lost);
                }
                /* Never send a line whose drop note didn't go out. */
                if (lost == 0 || sink_write(sink, note, note_len) == 0) {
                    (void)sink_write(sink, line, len);
                }
            }
            pthread_mutex_lock(&log_mutex);
        } else if (dropped != 0) {
            lost = dropped;
            dropped = 0;

            pthread_mutex_unlock(&log_mutex);
            fprintf(stderr, "[logger] %lu message(s) dropped: ring full\n", lost);
            pthread_mutex_lock(&log_mutex);
        } else if (events_dropped != 0) {
            lost = events_dropped;
            events_dropped = 0;
            sink = events_sink;

            pthread_mutex_unlock(&log_mutex);
            if (sink) {
                len = format_dropped(line, sizeof(line), lost);
                (void)sink_write(sink, line, len);
            }
            pthread_mutex_lock(&log_mutex);
        } else if (stop_requested) {
            break;                          /* drained and asked to stop */
        }

        if (head == tail) {
            /* Batch boundary: flush outside the lock. */
            sink = events_sink;
            pthread_mutex_unlock(&log_mutex);
            fflush(stderr);
            if (sink) {
                sink_flush(sink);
            }
            pthread_mutex_lock(&log_mutex);
        }
    }
    pthread_mutex_unlock(&log_mutex);

    fflush(stderr);
    return NULL;
}

static int start_writer(void)
{
    pthread_attr_t     attr;
    struct sched_param param;
    int                rc;

    rc = pthread_attr_init(&attr);
    if (rc != 0) {
        return rc;
    }
    pthread_attr_setinheritsched(&attr, PTHREAD_EXPLICIT_SCHED);
    pthread_attr_setschedpolicy(&attr, SCHED_RR);
    memset(&param, 0, sizeof(param));
    param.sched_priority = LOGGER_WRITER_PRIORITY;
    pthread_attr_setschedparam(&attr, &param);

    rc = pthread_create(&writer_thread, &attr, writer_main, NULL);
    pthread_attr_destroy(&attr);

    if (rc != 0) {
        /* e.g. EPERM on a host without RT privileges: inherit instead. */
        rc = pthread_create(&writer_thread, NULL, writer_main, NULL);
    }
#ifdef __QNX__
    if (rc == 0) {
        pthread_setname_np(writer_thread, "logger");   /* visible in pidin */
    }
#endif
    return rc;
}

/* =========================================================================
 * Public API
 * ========================================================================= */

int logger_init(void)
{
    pthread_mutexattr_t attr;
    int rc;

    /* Priority inheritance, so a low-priority thread that logs can't hold up a
       real-time one. */
    rc = pthread_mutexattr_init(&attr);
    if (rc != 0) {
        fprintf(stderr, "logger: mutexattr_init failed: %s\n", strerror(rc));
        return -1;
    }

    rc = pthread_mutexattr_setprotocol(&attr, PTHREAD_PRIO_INHERIT);
    if (rc != 0) {
        fprintf(stderr, "logger: setprotocol PRIO_INHERIT failed: %s\n",
                strerror(rc));
        pthread_mutexattr_destroy(&attr);
        return -1;
    }

    rc = pthread_mutex_init(&log_mutex, &attr);
    pthread_mutexattr_destroy(&attr);

    if (rc != 0) {
        fprintf(stderr, "logger: mutex_init failed: %s\n", strerror(rc));
        return -1;
    }

    rc = pthread_cond_init(&log_cond, NULL);
    if (rc != 0) {
        fprintf(stderr, "logger: cond_init failed: %s\n", strerror(rc));
        pthread_mutex_destroy(&log_mutex);
        return -1;
    }

    /*
     * Touch every ring page now, so the first log calls from a real-time
     * thread don't take page faults on the static buffer.
     */
    memset(ring, 0, sizeof(ring));
    memset(ring_len, 0, sizeof(ring_len));
    memset(ring_stream, 0, sizeof(ring_stream));
    memset(ring_drops_before, 0, sizeof(ring_drops_before));

    head = tail = dropped = events_dropped = 0;
    events_sink = NULL;
    events_on_error = NULL;
    stop_requested = 0;
    initialized = 1;

    rc = start_writer();
    if (rc == 0) {
        writer_running = 1;
    } else {
        writer_running = 0;
        fprintf(stderr, "logger: writer thread failed (%s); logging synchronously\n",
                strerror(rc));
    }
    return 0;
}

void logger_shutdown(void)
{
    if (!initialized) {
        return;
    }

    if (writer_running) {
        pthread_mutex_lock(&log_mutex);
        stop_requested = 1;
        pthread_cond_signal(&log_cond);
        pthread_mutex_unlock(&log_mutex);

        pthread_join(writer_thread, NULL);   /* drains the ring first */
        writer_running = 0;
    }

    initialized = 0;
    events_sink = NULL;
    events_on_error = NULL;
    pthread_cond_destroy(&log_cond);
    pthread_mutex_destroy(&log_mutex);
}

void logger_log(log_level_t level, const char *file, int line,
                const char *fmt, ...)
{
    struct timespec ts;
    struct tm       tm_buf;
    char            buf[LOG_LINE_MAX];
    va_list         args;
    int             n;
    size_t          len;

    if (level < LOG_MIN_LEVEL) {
        return;
    }

    if (!initialized) {
        fprintf(stderr, "[NO_INIT] ");
        va_start(args, fmt);
        vfprintf(stderr, fmt, args);
        va_end(args);
        fprintf(stderr, "\n");
        return;
    }

    /* Taken at call time, so it shows when the event happened. */
    clock_gettime(CLOCK_REALTIME, &ts);
    localtime_r(&ts.tv_sec, &tm_buf);

    /* Log only the basename of __FILE__, with '/' or '\\' separators. */
    {
        const char *slash = strrchr(file, '/');
        const char *bslash = strrchr(file, '\\');
        if (bslash && (!slash || bslash > slash))
            slash = bslash;
        if (slash)
            file = slash + 1;
    }

    n = snprintf(buf, sizeof(buf),
                 "[%04d-%02d-%02d %02d:%02d:%02d.%03ld] [%s] [%s:%d] ",
                 tm_buf.tm_year + 1900, tm_buf.tm_mon + 1, tm_buf.tm_mday,
                 tm_buf.tm_hour, tm_buf.tm_min, tm_buf.tm_sec,
                 ts.tv_nsec / 1000000L,
                 (level >= 0 && level <= LOG_ERROR) ? level_names[level] : "?????",
                 file, line);
    len = (n < 0) ? 0 : ((size_t)n < sizeof(buf) ? (size_t)n : sizeof(buf) - 1);

    va_start(args, fmt);
    n = vsnprintf(buf + len, sizeof(buf) - len, fmt, args);
    va_end(args);
    if (n > 0) {
        len += (size_t)n;
    }

    /* Room for "\n"; mark truncation with "...". */
    if (len > sizeof(buf) - 2) {
        len = sizeof(buf) - 2;
        /* NOLINTNEXTLINE(bugprone-not-null-terminated-result): buf is length-counted */
        memcpy(buf + len - 3, "...", 3);
    }
    buf[len++] = '\n';

    pthread_mutex_lock(&log_mutex);
    if (!writer_running) {
        fwrite(buf, 1, len, stderr);
        fflush(stderr);
    } else if (pthread_equal(pthread_self(), writer_thread)) {
        /* A sink-error handler's line. Queued, it could find the ring full,
           and this thread already does all stderr output. */
        pthread_mutex_unlock(&log_mutex);
        fwrite(buf, 1, len, stderr);
        return;
    } else {
        if (ring_push(STREAM_LOG, buf, len, 0) != 0) {
            dropped++;
        }
        pthread_cond_signal(&log_cond);
    }
    pthread_mutex_unlock(&log_mutex);
}

int logger_events_enable(FILE *sink, void (*on_sink_error)(int err))
{
    if (!initialized || (sink && !writer_running)) {
        return sink ? -1 : 0;
    }
    pthread_mutex_lock(&log_mutex);
    events_sink = sink;
    events_on_error = sink ? on_sink_error : NULL;
    pthread_mutex_unlock(&log_mutex);
    return 0;
}

int logger_events_enabled(void)
{
    int on;

    if (!initialized) {
        return 0;
    }
    pthread_mutex_lock(&log_mutex);
    on = events_sink != NULL;
    pthread_mutex_unlock(&log_mutex);
    return on;
}

void logger_emit_event(const char *line, size_t len)
{
    if (!initialized) {
        return;
    }

    pthread_mutex_lock(&log_mutex);
    if (!events_sink) {
        pthread_mutex_unlock(&log_mutex);
        return;
    }
    if (len > LOG_LINE_MAX - 1 ||
        ring_push(STREAM_EVENT, line, len, events_dropped) != 0) {
        events_dropped++;
    } else {
        events_dropped = 0;
    }
    pthread_cond_signal(&log_cond);
    pthread_mutex_unlock(&log_mutex);
}
