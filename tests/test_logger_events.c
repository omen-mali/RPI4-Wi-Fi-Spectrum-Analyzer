/**
 * @file test_logger_events.c
 * @brief The logger's event stream: sink routing, drops, sink failure (logger.c).
 *
 * The stalled-sink tests pre-fill a pipe, so the writer thread blocks on its
 * first write and everything emitted afterwards stays queued until the test
 * starts reading.
 */

#define _GNU_SOURCE   /* fopencookie */

#include "log_capture.h"
#include "test.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static atomic_int sink_error_calls;
static atomic_int sink_error_errno;
static void on_sink_error(int err);

#define DROPPED_KEY "{\"schema\":1,\"type\":\"dropped\",\"count\":"

static char sink_buf_[1024 * 1024];

/** The whole of @p f as a string (valid until the next call). */
static const char *read_all(FILE *f)
{
    size_t n;

    fflush(f);
    rewind(f);
    n = fread(sink_buf_, 1, sizeof(sink_buf_) - 1, f);
    sink_buf_[n] = '\0';
    return sink_buf_;
}

static void emit(const char *line)
{
    logger_emit_event(line, strlen(line));
}

/** Sum of the counts in the `dropped` events in @p out. */
static long dropped_events(const char *out)
{
    long sum = 0;

    for (const char *p = out; (p = strstr(p, DROPPED_KEY)) != NULL; p++) {
        sum += atol(p + sizeof(DROPPED_KEY) - 1);
    }
    return sum;
}

static long count_of(const char *hay, const char *needle)
{
    long n = 0;

    for (const char *p = hay; (p = strstr(p, needle)) != NULL; p++) {
        n++;
    }
    return n;
}

static void sleep_ms(long ms)
{
    struct timespec t = { ms / 1000, (ms % 1000) * 1000000L };
    nanosleep(&t, NULL);
}

/* --- stalled sink: a pipe the test reads only when it chooses ------------ */

typedef struct {
    int       fds[2];
    FILE     *sink;
    pthread_t reader;
    int       reading;
    size_t    len;
    char      buf[1024 * 1024];
} stall_t;

static stall_t stall;

static int stall_open(void)
{
    char junk[4096];
    int  flags;

    memset(&stall, 0, sizeof(stall));
    if (pipe(stall.fds) != 0) {
        return -1;
    }
    memset(junk, '#', sizeof(junk));
    junk[sizeof(junk) - 1] = '\n';
    flags = fcntl(stall.fds[1], F_GETFL);
    fcntl(stall.fds[1], F_SETFL, flags | O_NONBLOCK);
    while (write(stall.fds[1], junk, sizeof(junk)) > 0) {
    }
    fcntl(stall.fds[1], F_SETFL, flags);
    stall.sink = fdopen(stall.fds[1], "w");
    if (!stall.sink) {
        return -1;
    }
    setvbuf(stall.sink, NULL, _IONBF, 0);
    return 0;
}

/** Read to EOF, keeping only what follows the '#' filler. */
static void *stall_reader(void *arg)
{
    char    chunk[4096];
    ssize_t n;
    int     filler = 1;

    (void)arg;
    while ((n = read(stall.fds[0], chunk, sizeof(chunk))) > 0) {
        for (ssize_t i = 0; i < n; i++) {
            if (filler && (chunk[i] == '#' || chunk[i] == '\n')) {
                continue;
            }
            filler = 0;
            if (stall.len < sizeof(stall.buf) - 1) {
                stall.buf[stall.len++] = chunk[i];
            }
        }
    }
    return NULL;
}

static void stall_release(void)
{
    stall.reading = pthread_create(&stall.reader, NULL, stall_reader, NULL) == 0;
    CHECK(stall.reading);
}

/** Close to signal EOF; return what the reader kept. */
static const char *stall_close(void)
{
    fclose(stall.sink);
    if (stall.reading) {
        pthread_join(stall.reader, NULL);
    }
    close(stall.fds[0]);
    stall.buf[stall.len] = '\0';
    return stall.buf;
}

static void test_events_go_to_sink_not_stderr(void)
{
    FILE *sink = tmpfile();

    if (!sink) {
        CHECK(sink != NULL);
        return;
    }
    log_capture_begin();
    CHECK_EQ_INT(logger_events_enable(sink, NULL), 0);
    CHECK_EQ_INT(logger_events_enabled(), 1);
    emit("{\"a\":1}");
    LOG_INF("x");
    emit("{\"a\":2}");
    const char *log = log_capture_end();

    CHECK(log_contains(log, "] x\n"));
    CHECK(!log_contains(log, "{\"a\":"));
    CHECK_STR(read_all(sink), "{\"a\":1}\n{\"a\":2}\n");
    fclose(sink);
}

static void test_events_disabled_writes_nothing(void)
{
    FILE *sink = tmpfile();

    if (!sink) {
        CHECK(sink != NULL);
        return;
    }
    log_capture_begin();
    logger_events_enable(sink, NULL);
    CHECK_EQ_INT(logger_events_enable(NULL, NULL), 0);
    CHECK_EQ_INT(logger_events_enabled(), 0);
    emit("{\"off\":1}");
    const char *log = log_capture_end();

    CHECK(!log_contains(log, "{\"off\":1}"));
    CHECK_STR(read_all(sink), "");
    fclose(sink);
}

static void test_events_off_after_init(void)
{
    log_capture_begin();
    CHECK_EQ_INT(logger_events_enabled(), 0);
    (void)log_capture_end();
}

static void test_events_max_length_delivered(void)
{
    static char line[LOG_LINE_MAX + 1];
    static char expected[LOG_LINE_MAX + 1];
    FILE *sink = tmpfile();

    if (!sink) {
        CHECK(sink != NULL);
        return;
    }
    memset(line, 'x', LOG_LINE_MAX);
    memcpy(expected, line, LOG_LINE_MAX - 1);
    expected[LOG_LINE_MAX - 1] = '\n';

    log_capture_begin();
    logger_events_enable(sink, NULL);
    logger_emit_event(line, LOG_LINE_MAX - 1);
    (void)log_capture_end();

    CHECK_STR(read_all(sink), expected);
    fclose(sink);
}

static void test_events_too_long_is_dropped(void)
{
    static char line[LOG_LINE_MAX + 1];
    FILE *sink = tmpfile();

    if (!sink) {
        CHECK(sink != NULL);
        return;
    }
    memset(line, 'x', LOG_LINE_MAX);

    log_capture_begin();
    logger_events_enable(sink, NULL);
    logger_emit_event(line, LOG_LINE_MAX);
    {
        struct stat st = { 0 };

        for (int i = 0; i < 500 && st.st_size == 0; i++) {   /* reported while idle */
            sleep_ms(2);
            fstat(fileno(sink), &st);
        }
        CHECK(st.st_size > 0);
    }
    (void)log_capture_end();

    CHECK_STR(read_all(sink), DROPPED_KEY "1}\n");
    fclose(sink);
}

static void test_log_reusing_event_slot_stays_on_stderr(void)
{
    struct stat st = { 0 };
    FILE *sink = tmpfile();

    if (!sink) {
        CHECK(sink != NULL);
        return;
    }
    log_capture_begin();
    logger_events_enable(sink, NULL);
    emit("{\"e\":1}");                       /* slot 0 */
    for (int i = 0; i < 500 && st.st_size == 0; i++) {
        sleep_ms(2);
        fstat(fileno(sink), &st);
    }
    CHECK(st.st_size > 0);                   /* slot 0 is free again */
    for (int i = 0; i < LOG_RING_ENTRIES; i++) {
        LOG_INF("reuse %d", i);              /* the last one lands in slot 0 */
        if (i % 64 == 63) {
            sleep_ms(5);                     /* let the writer keep up */
        }
    }
    const char *log = log_capture_end();

    CHECK_STR(read_all(sink), "{\"e\":1}\n");
    CHECK(log_contains(log, "reuse 1023\n"));
    fclose(sink);
}

/**
 * @return 0 if every seq is delivered in order or counted where it's missing,
 *         and the oldest LOG_RING_ENTRIES all arrived.
 */
static int check_seq_stream(const char *out, long total)
{
    long next = 0;

    for (const char *p = out; p && *p; p = strchr(p, '\n'), p = p ? p + 1 : NULL) {
        char want[32];
        int  n = snprintf(want, sizeof(want), "{\"seq\":%ld}\n", next);

        if (strncmp(p, want, (size_t)n) == 0) {
            next++;
        } else if (next >= LOG_RING_ENTRIES &&
                   strncmp(p, DROPPED_KEY, sizeof(DROPPED_KEY) - 1) == 0) {
            next += atol(p + sizeof(DROPPED_KEY) - 1);
        } else {
            return -1;
        }
    }
    return next == total ? 0 : -1;
}

static void test_events_ring_full_never_waits(void)
{
    const int total = LOG_RING_ENTRIES + 10;
    char      line[32];

    if (stall_open() != 0) {
        CHECK(0);
        return;
    }
    log_capture_begin();
    logger_events_enable(stall.sink, NULL);
    for (int i = 0; i < total; i++) {        /* returns although nothing drains */
        int n = snprintf(line, sizeof(line), "{\"seq\":%d}", i);
        logger_emit_event(line, (size_t)n);
    }
    LOG_INF("while full 1");                 /* the writer frees at most one slot */
    LOG_INF("while full 2");
    stall_release();
    const char *log = log_capture_end();
    const char *out = stall_close();

    long lines = count_of(out, "{\"seq\":");
    long drops = dropped_events(out);
    CHECK_EQ_INT(lines + drops, total);
    CHECK(drops >= total - LOG_RING_ENTRIES - 1);
    CHECK_EQ_INT(check_seq_stream(out, total), 0);
    CHECK(log_contains(log, "[logger] 1 message(s) dropped") ||
          log_contains(log, "[logger] 2 message(s) dropped"));
}

static void test_events_drop_reported_before_next_event(void)
{
    static char big[LOG_LINE_MAX + 1];

    memset(big, 'x', LOG_LINE_MAX);
    if (stall_open() != 0) {
        CHECK(0);
        return;
    }
    log_capture_begin();
    logger_events_enable(stall.sink, NULL);
    emit("{\"t\":\"scan\"}");
    logger_emit_event(big, LOG_LINE_MAX);    /* a lost AP line */
    emit("{\"t\":\"analysis\"}");
    stall_release();
    for (int i = 0; i < LOG_RING_ENTRIES; i++) {   /* a lap reuses the noted slot */
        char line[32];
        int  n = snprintf(line, sizeof(line), "{\"lap\":%d}", i);

        logger_emit_event(line, (size_t)n);
        if (i % 64 == 63) {
            sleep_ms(5);
        }
    }
    (void)log_capture_end();
    const char *out = stall_close();

    static const char first[] =
        "{\"t\":\"scan\"}\n" DROPPED_KEY "1}\n{\"t\":\"analysis\"}\n";
    CHECK(strncmp(out, first, sizeof(first) - 1) == 0);
    /* Every lap event is delivered or counted once; a stale count adds one. */
    CHECK_EQ_INT(count_of(out, "{\"lap\":") + dropped_events(out),
                 LOG_RING_ENTRIES + 1);
}

/* --- a sink whose first write blocks until released and second fails ----- */

static atomic_int cookie_calls;
static atomic_int cookie_release;
static char       cookie_buf[4096];
static size_t     cookie_len;

static ssize_t cookie_write(void *c, const char *buf, size_t size)
{
    int call = atomic_fetch_add(&cookie_calls, 1) + 1;

    (void)c;
    if (call == 1) {
        while (!atomic_load(&cookie_release)) {
            sleep_ms(1);
        }
    } else if (call == 2) {
        errno = EIO;
        return -1;
    }
    if (cookie_len + size < sizeof(cookie_buf)) {
        memcpy(cookie_buf + cookie_len, buf, size);
        cookie_len += size;
    }
    return (ssize_t)size;
}

static ssize_t block_then_fail(void *c, const char *buf, size_t size)
{
    (void)c;
    (void)buf;
    (void)size;
    atomic_fetch_add(&cookie_calls, 1);
    while (!atomic_load(&cookie_release)) {
        sleep_ms(1);
    }
    errno = EPIPE;
    return 0;
}

static void log_sink_error(int err)
{
    LOG_WRN("handler saw errno %d", err);
}

static void test_handler_log_line_survives_a_full_ring(void)
{
    cookie_io_functions_t io = { NULL, block_then_fail, NULL, NULL };
    FILE *sink = fopencookie(NULL, "w", io);

    if (!sink) {
        CHECK(sink != NULL);
        return;
    }
    setvbuf(sink, NULL, _IONBF, 0);
    atomic_store(&cookie_calls, 0);
    atomic_store(&cookie_release, 0);
    log_capture_begin();
    logger_events_enable(sink, log_sink_error);
    emit("{\"e\":1}");
    for (int i = 0; i < 500 && atomic_load(&cookie_calls) == 0; i++) {
        sleep_ms(10);
    }
    for (int i = 0; i < LOG_RING_ENTRIES + 5; i++) {
        LOG_INF("fill %d", i);
    }
    atomic_store(&cookie_release, 1);
    const char *log = log_capture_end();

    CHECK_EQ_INT(count_of(log, "handler saw errno"), 1);
    CHECK(log_contains(log, "[logger] 5 message(s) dropped"));
    fclose(sink);
}

static void test_events_failed_note_skips_its_line(void)
{
    static char big[LOG_LINE_MAX + 1];
    FILE *sink;

#ifdef __APPLE__
    sink = funopen(NULL, NULL, (int (*)(void *, const char *, int))cookie_write, NULL, NULL);
#else
    cookie_io_functions_t io = { NULL, cookie_write, NULL, NULL };
    sink = fopencookie(NULL, "w", io);
#endif
    if (!sink) {
        CHECK(sink != NULL);
        return;
    }
    setvbuf(sink, NULL, _IONBF, 0);
    memset(big, 'x', LOG_LINE_MAX);
    atomic_store(&cookie_calls, 0);
    atomic_store(&cookie_release, 0);
    atomic_store(&sink_error_calls, 0);
    atomic_store(&sink_error_errno, 0);
    cookie_len = 0;

    log_capture_begin();
    logger_events_enable(sink, on_sink_error);
    emit("{\"first\":1}");                  /* write 1: held */
    for (int i = 0; i < 2000 && atomic_load(&cookie_calls) == 0; i++) {
        sleep_ms(1);
    }
    CHECK_EQ_INT(atomic_load(&cookie_calls), 1);
    logger_emit_event(big, LOG_LINE_MAX);    /* lost: a note rides on the next */
    emit("{\"t\":\"analysis\"}");           /* note = write 2, which fails */
    atomic_store(&cookie_release, 1);
    for (int i = 0; i < 500 && logger_events_enabled(); i++) {
        sleep_ms(2);
    }
    (void)log_capture_end();

    cookie_buf[cookie_len] = '\0';
    CHECK_STR(cookie_buf, "{\"first\":1}\n");   /* no analysis without its note */
    CHECK_EQ_INT(atomic_load(&sink_error_calls), 1);
    CHECK_EQ_INT(atomic_load(&sink_error_errno), EIO);
    fclose(sink);
}

static atomic_int handler_saw_enabled;

/** Calls back into the logger, so a handler run under the ring mutex deadlocks. */
static void on_sink_error(int err)
{
    atomic_store(&handler_saw_enabled, logger_events_enabled());
    atomic_store(&sink_error_errno, err);
    atomic_fetch_add(&sink_error_calls, 1);
}

/** Emit into a pipe whose reader has gone; @p unbuffered makes fwrite fail. */
static void run_sink_error(int unbuffered)
{
    int   fds[2];
    FILE *sink;

    signal(SIGPIPE, SIG_IGN);
    if (pipe(fds) != 0) {
        CHECK(0);
        return;
    }
    close(fds[0]);
    sink = fdopen(fds[1], "w");
    if (!sink) {
        CHECK(sink != NULL);
        close(fds[1]);
        return;
    }
    if (unbuffered) {
        setvbuf(sink, NULL, _IONBF, 0);
    }

    atomic_store(&sink_error_calls, 0);
    atomic_store(&sink_error_errno, 0);
    atomic_store(&handler_saw_enabled, -1);
    log_capture_begin();
    logger_events_enable(sink, on_sink_error);
    emit("{\"a\":1}");
    for (int i = 0; i < 500 && logger_events_enabled(); i++) {
        sleep_ms(10);
    }
    CHECK_EQ_INT(logger_events_enabled(), 0);
    emit("{\"a\":2}");
    emit("{\"a\":3}");
    (void)log_capture_end();                 /* joins the writer */

    CHECK_EQ_INT(atomic_load(&sink_error_calls), 1);
    CHECK_EQ_INT(atomic_load(&handler_saw_enabled), 0);
    CHECK_EQ_INT(atomic_load(&sink_error_errno), EPIPE);
    fclose(sink);
}

static void test_events_flush_error_calls_handler(void)
{
    run_sink_error(0);
}

static void test_events_write_error_calls_handler(void)
{
    run_sink_error(1);
}

int main(void)
{
    RUN(test_events_go_to_sink_not_stderr);
    RUN(test_events_disabled_writes_nothing);
    RUN(test_events_off_after_init);
    RUN(test_events_max_length_delivered);
    RUN(test_events_too_long_is_dropped);
    RUN(test_log_reusing_event_slot_stays_on_stderr);
    RUN(test_events_ring_full_never_waits);
    RUN(test_events_drop_reported_before_next_event);
    RUN(test_handler_log_line_survives_a_full_ring);
    RUN(test_events_failed_note_skips_its_line);
    RUN(test_events_flush_error_calls_handler);
    RUN(test_events_write_error_calls_handler);
    return test_finish();
}
