/**
 * @file test_main.c
 * @brief main()'s -j/-J paths: signals, a lost reader, write errors, exit status.
 *
 * Each test runs main.c (built as analyzer_main) in a forked child on the fake
 * libwpactrl. Two calls out of main.c are wrapped at link time:
 * thread_manager_create(), because CI may not use real-time priorities, and
 * logger_events_enable(), to make it fail.
 */

#define _GNU_SOURCE   /* fopencookie */

#include "fake_wpa_ctrl.h"
#include "logger.h"
#include "test.h"
#include "thread_manager.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#define WAIT_MS 10000

#define LOST     "Event output failed (No space left"
#define GOES_ON  "continuing without JSON output"
#define ANALYSIS "\"type\":\"analysis\""
#define READ_ONE "Widths: 1 of 8 APs"   /* with wide_ap */

int analyzer_main(int argc, char *argv[]);

typedef enum { OUT_PIPE, OUT_FULL_DISK, OUT_FAILS_AT_SHUTDOWN } out_t;

typedef struct {
    pid_t  pid;
    int    out;                 /* read end of the child's stdout, -1: closed */
    FILE  *err;                 /* the child's stderr */
    size_t len;
    char   buf[256 * 1024];
    char   log[1024 * 1024];
} child_t;

static child_t child;

/* Set before start(), cleared by it in the parent. */
static int enable_fails;
static int threads_fail;
static int shutdown_errno;      /* what OUT_FAILS_AT_SHUTDOWN fails with */
static int wide_ap;             /* AP 70 on 5180 MHz answers with 80 MHz */

/* --- child side ---------------------------------------------------------- */

int __real_logger_events_enable(FILE *sink, void (*on_sink_error)(int err));
int __wrap_logger_events_enable(FILE *sink, void (*on_sink_error)(int err));
int __wrap_thread_manager_create(managed_thread_t *thread, const thread_config_t *config);

int __wrap_logger_events_enable(FILE *sink, void (*on_sink_error)(int err))
{
    return enable_fails ? -1 : __real_logger_events_enable(sink, on_sink_error);
}

int __wrap_thread_manager_create(managed_thread_t *thread, const thread_config_t *config)
{
    thread->name = config->name;
    thread->created = !threads_fail &&
                      pthread_create(&thread->tid, NULL, config->entry_func,
                                     config->entry_arg) == 0;
    return thread->created ? 0 : -1;
}

static ssize_t fail_at_shutdown(void *fd, const char *buf, size_t size)
{
    if (memmem(buf, size, "\"shutdown\"", 10)) {
        errno = shutdown_errno;
        return 0;
    }
    return write(*(int *)fd, buf, size);
}

static void run_child(const char *flag, out_t kind, int fd)
{
    static int pipe_fd;
    char  prog[] = "analyzer", period[] = "-p", ms[] = "1000", json[4];
    char *argv[] = { prog, period, ms, json, NULL };

    alarm(30);
    if (kind == OUT_FULL_DISK) {
        fd = open("/dev/full", O_WRONLY);
    }
    if (dup2(fileno(child.err), STDERR_FILENO) < 0 || dup2(fd, STDOUT_FILENO) < 0) {
        _exit(99);
    }
    if (kind == OUT_FAILS_AT_SHUTDOWN) {
        cookie_io_functions_t io = { NULL, fail_at_shutdown, NULL, NULL };

        pipe_fd = fd;
        stdout = fopencookie(&pipe_fd, "w", io);
    } else {
        close(fd);              /* so the parent sees EOF when stdout closes */
    }
    snprintf(json, sizeof(json), "%s", flag);

    fake_wpa_reset();
    fake_wpa_set_reply("SCAN", 0, "OK\n");
    fake_wpa_set_reply_file("SCAN_RESULTS", "basic.txt");
    fake_wpa_set_reply_file("STATUS", "status-completed.txt");
    for (int i = 1; i <= 8; i++) {
        char cmd[64];

        snprintf(cmd, sizeof(cmd), "BSS 02:00:00:00:00:%d0 MASK=0x402", i);
        fake_wpa_set_reply(cmd, 0, "");
    }
    if (wide_ap) {
        fake_wpa_set_reply("BSS 02:00:00:00:00:70 MASK=0x402", 0,
                           "bssid=02:00:00:00:00:70\nie=0003616263c003012a00\n");
    }
    exit(analyzer_main(4, argv));   /* not _exit(): LeakSanitizer runs at exit */
}

/* --- parent side --------------------------------------------------------- */

/** Start a child. A setup failure ends the whole test. */
static void start(const char *flag, out_t kind)
{
    int fds[2];

    memset(&child, 0, sizeof(child));
    child.err = tmpfile();
    if (!child.err || pipe(fds) != 0) {
        perror("test_main: setup");
        exit(1);
    }
    fflush(NULL);
    child.pid = fork();
    if (child.pid < 0) {
        perror("test_main: fork");
        exit(1);
    }
    if (child.pid == 0) {
        close(fds[0]);
        run_child(flag, kind, fds[1]);
    }
    close(fds[1]);
    child.out = fds[0];
    enable_fails = threads_fail = shutdown_errno = wide_ap = 0;
}

/** Collect output until it holds @p what, or to EOF if NULL. 0, or -1. */
static int read_until(const char *what)
{
    struct pollfd p = { child.out, POLLIN, 0 };

    while (!what || !strstr(child.buf, what)) {
        ssize_t n;

        if (poll(&p, 1, WAIT_MS) <= 0) {
            return -1;
        }
        n = read(child.out, child.buf + child.len, sizeof(child.buf) - 1 - child.len);
        if (n <= 0) {
            return what ? -1 : 0;
        }
        child.len += (size_t)n;
    }
    return 0;
}

static void close_reader(void)
{
    close(child.out);
    child.out = -1;
}

/** The child's log so far. */
static const char *read_log(void)
{
    ssize_t n = pread(fileno(child.err), child.log, sizeof(child.log) - 1, 0);

    child.log[n > 0 ? n : 0] = '\0';
    return child.log;
}

/** 0 once the log shows @p cycles whole scan cycles after the line with @p what, or -1. */
static int wait_cycles_after(const char *what, int cycles)
{
    for (int i = 0; i < WAIT_MS / 10; i++) {
        const char *p = strstr(read_log(), what);

        p = p ? strstr(p, "command: SCAN\n") : NULL;
        for (int n = 0; p && n < cycles; n++) {
            p = strstr(p, "Analysis complete");
            p = p ? p + 1 : NULL;
        }
        if (p) {
            return 0;
        }
        poll(NULL, 0, 10);
    }
    return -1;
}

static int wait_cycle_after(const char *what)
{
    return wait_cycles_after(what, 1);
}

/** 0 once the log holds @p what, or -1. */
static int wait_log(const char *what)
{
    for (int i = 0; i < WAIT_MS / 10; i++) {
        if (strstr(read_log(), what)) {
            return 0;
        }
        poll(NULL, 0, 10);
    }
    return -1;
}

static int log_count(const char *what)
{
    int n = 0;

    for (const char *p = child.log; (p = strstr(p, what)) != NULL; p++) {
        n++;
    }
    return n;
}

/**
 * Wait for the child: its exit status, or -N if signal N killed it. A
 * sanitizer report fails the test whatever the status, since the child's
 * stderr isn't shown and a report can end in an expected status.
 */
static int finish(void)
{
    int status = 0;

    waitpid(child.pid, &status, 0);
    if (child.out >= 0) {
        close_reader();
    }
    (void)read_log();
    fclose(child.err);
    CHECK_EQ_INT(log_count("Sanitizer") + log_count("runtime error:"), 0);
    return WIFEXITED(status) ? WEXITSTATUS(status) : -WTERMSIG(status);
}

static int ends_with(const char *s, const char *tail)
{
    size_t n = strlen(s), t = strlen(tail);

    return n >= t && strcmp(s + n - t, tail) == 0;
}

/** Start with a sink that fails on the shutdown event, stop, wait. */
static int run_failing_at_shutdown(const char *flag, int err)
{
    shutdown_errno = err;
    start(flag, OUT_FAILS_AT_SHUTDOWN);
    CHECK_EQ_INT(read_until(ANALYSIS), 0);
    kill(child.pid, SIGTERM);
    CHECK_EQ_INT(read_until(NULL), 0);
    CHECK(strstr(child.buf, "shutdown") == NULL);
    return finish();
}

/* --- -j: stops when its output ends -------------------------------------- */

static void test_sigint_stops_cleanly(void)
{
    static const char first[] = "{\"schema\":2,\"type\":\"start\",";

    start("-j", OUT_PIPE);
    CHECK_EQ_INT(read_until(ANALYSIS), 0);
    kill(child.pid, SIGINT);
    CHECK_EQ_INT(read_until(NULL), 0);
    CHECK_EQ_INT(finish(), 0);
    CHECK(strncmp(child.buf, first, sizeof(first) - 1) == 0);
    CHECK(ends_with(child.buf, "{\"schema\":2,\"type\":\"shutdown\",\"exit_code\":0}\n"));
}

static void test_closed_reader_is_a_clean_stop(void)
{
    start("-j", OUT_PIPE);
    CHECK_EQ_INT(read_until(ANALYSIS), 0);
    close_reader();
    CHECK_EQ_INT(finish(), 0);
    CHECK_EQ_INT(log_count("Event output closed, stopping"), 1);
}

static void test_reader_closing_during_shutdown_is_clean(void)
{
    CHECK_EQ_INT(run_failing_at_shutdown("-j", EPIPE), 0);
    CHECK_EQ_INT(log_count("Event output"), 0);
}

static void test_full_disk_is_a_failure(void)
{
    start("-j", OUT_FULL_DISK);
    CHECK_EQ_INT(finish(), 1);
    CHECK_EQ_INT(log_count(LOST), 1);
}

static void test_write_error_during_shutdown_is_a_failure(void)
{
    CHECK_EQ_INT(run_failing_at_shutdown("-j", ENOSPC), 1);
    CHECK_EQ_INT(log_count(LOST), 1);
}

static void test_events_unavailable_is_a_failure(void)
{
    enable_fails = 1;
    start("-j", OUT_PIPE);
    CHECK_EQ_INT(finish(), 1);
    CHECK_EQ_INT(log_count("JSON events unavailable"), 1);
}

/** READ_ONE lines after the GOES_ON line, or -1 without it. */
static int widths_after_goes_on(void)
{
    const char *p = strstr(child.log, GOES_ON);
    int n = 0;

    if (!p) {
        return -1;
    }
    for (; (p = strstr(p, READ_ONE)) != NULL; p++) {
        n++;
    }
    return n;
}

static void test_json_run_logs_widths(void)
{
    start("-j", OUT_PIPE);
    CHECK_EQ_INT(read_until(ANALYSIS), 0);
    CHECK_EQ_INT(wait_log("Widths: 0 of 8 APs"), 0);
    kill(child.pid, SIGINT);
    CHECK_EQ_INT(read_until(NULL), 0);
    CHECK_EQ_INT(finish(), 0);
}

/** The cover= value on channel 40's first DEBUG line, or -1 if none appears. */
static double cover_on_ch40(void)
{
    for (int i = 0; i < WAIT_MS / 10; i++) {
        const char *p = strstr(read_log(), "(5200 MHz) [5G]");
        double cover;

        if (p && strchr(p, '\n') && (p = strstr(p, " cover=")) != NULL &&
            sscanf(p, " cover=%lf", &cover) == 1) {
            return cover;
        }
        poll(NULL, 0, 10);
    }
    return -1;
}

static void test_cover_load_same_with_and_without_json(void)
{
    double plain, json;

    wide_ap = 1;
    start("-T0", OUT_PIPE);
    plain = cover_on_ch40();
    kill(child.pid, SIGINT);
    CHECK_EQ_INT(finish(), 0);

    wide_ap = 1;
    start("-j", OUT_PIPE);
    CHECK_EQ_INT(read_until(ANALYSIS), 0);
    json = cover_on_ch40();
    kill(child.pid, SIGINT);
    CHECK_EQ_INT(read_until(NULL), 0);
    CHECK_EQ_INT(finish(), 0);

    CHECK(plain > 0.00005);                     /* prints as more than 0.0000 */
    CHECK_NEAR(plain, json, 0);
}

/* --- -J: scans on without it ---------------------------------------------- */

static void test_optional_full_disk_scans_on(void)
{
    wide_ap = 1;
    start("-J", OUT_FULL_DISK);
    CHECK_EQ_INT(wait_cycles_after(GOES_ON, 2), 0);
    kill(child.pid, SIGINT);
    CHECK_EQ_INT(finish(), 0);
    CHECK_EQ_INT(log_count(GOES_ON), 1);
    CHECK(widths_after_goes_on() >= 2);
}

static void test_bss_requests_continue_after_json_failure(void)
{
    wide_ap = 1;
    start("-J", OUT_PIPE);
    CHECK_EQ_INT(read_until(ANALYSIS), 0);
    CHECK_EQ_INT(wait_log(READ_ONE), 0);
    close_reader();
    CHECK_EQ_INT(wait_cycles_after(GOES_ON, 2), 0);
    kill(child.pid, SIGINT);
    CHECK_EQ_INT(finish(), 0);
    CHECK_EQ_INT(log_count(GOES_ON), 1);
    CHECK(widths_after_goes_on() >= 2);
}

static void test_optional_error_during_shutdown_is_clean(void)
{
    CHECK_EQ_INT(run_failing_at_shutdown("-J", ENOSPC), 0);
    CHECK_EQ_INT(log_count(GOES_ON), 1);
}

static void test_optional_events_unavailable_scans_on(void)
{
    enable_fails = 1;
    start("-J", OUT_PIPE);
    CHECK_EQ_INT(wait_cycle_after("JSON events unavailable"), 0);
    kill(child.pid, SIGINT);
    CHECK_EQ_INT(read_until(NULL), 0);
    CHECK_EQ_INT(finish(), 0);
    CHECK_STR(child.buf, "");
    CHECK(log_count("Widths:") > 0);
}

static void test_optional_keeps_a_real_failure(void)
{
    threads_fail = 1;
    start("-J", OUT_FULL_DISK);
    CHECK_EQ_INT(finish(), 1);
}

#define RUN_SHOWING_LOG(fn)                                           \
    do {                                                              \
        unsigned long before_ = test_failures_;                       \
        RUN(fn);                                                      \
        if (test_failures_ != before_) {                              \
            printf("--- child log\n%s---\n", child.log);              \
        }                                                             \
    } while (0)

int main(void)
{
    RUN_SHOWING_LOG(test_sigint_stops_cleanly);
    RUN_SHOWING_LOG(test_closed_reader_is_a_clean_stop);
    RUN_SHOWING_LOG(test_reader_closing_during_shutdown_is_clean);
    RUN_SHOWING_LOG(test_full_disk_is_a_failure);
    RUN_SHOWING_LOG(test_write_error_during_shutdown_is_a_failure);
    RUN_SHOWING_LOG(test_events_unavailable_is_a_failure);
    RUN_SHOWING_LOG(test_json_run_logs_widths);
    RUN_SHOWING_LOG(test_cover_load_same_with_and_without_json);
    RUN_SHOWING_LOG(test_optional_full_disk_scans_on);
    RUN_SHOWING_LOG(test_bss_requests_continue_after_json_failure);
    RUN_SHOWING_LOG(test_optional_error_during_shutdown_is_clean);
    RUN_SHOWING_LOG(test_optional_events_unavailable_scans_on);
    RUN_SHOWING_LOG(test_optional_keeps_a_real_failure);
    return test_finish();
}
