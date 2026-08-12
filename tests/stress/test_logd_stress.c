/* End-to-end overload and lifecycle coverage for the logger datagram path. */

#include <errno.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include "test_output.h"
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "libtetrisutil/logmsg.h"

#define LOGD_BIN "bin/tetrislogd"
#define FLOOD_ATTEMPTS 20000
#define POST_ROTATION_RECORDS 64
#define START_TIMEOUT_MS 3000
#define STOP_TIMEOUT_MS 5000
#define SEND_TIMEOUT_MS 5000

typedef struct
{
    char dir[PATH_MAX];
    char rc_path[PATH_MAX];
    char socket_path[PATH_MAX];
    char log_path[PATH_MAX];
    char rotated_path[PATH_MAX];
    pid_t daemon;
} fixture_t;

static int tests_run;
static int tests_failed;
static fixture_t *active_fixture;

#define CHECK(condition, message)                                             \
    do                                                                         \
    {                                                                          \
        if (!(condition))                                                      \
        {                                                                      \
            test_output_failure_detail(message, __FILE__, __LINE__);         \
            return -1;                                                         \
        }                                                                      \
    } while (0)

static long now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}

static void nap_ms(int milliseconds)
{
    struct timespec ts = {.tv_sec = milliseconds / 1000,
                          .tv_nsec = (long)(milliseconds % 1000) * 1000000L};
    nanosleep(&ts, NULL);
}

static int wait_for_socket(const char *path, int timeout_ms)
{
    struct stat st;

    for (int elapsed = 0; elapsed < timeout_ms; elapsed += 10)
    {
        if (lstat(path, &st) == 0 && S_ISSOCK(st.st_mode))
            return 0;
        nap_ms(10);
    }
    return -1;
}

static int read_file(const char *path, char *buf, size_t cap)
{
    FILE *file = fopen(path, "r");
    if (file == NULL)
        return -1;

    size_t used = fread(buf, 1, cap - 1, file);
    int failed = ferror(file);
    fclose(file);
    if (failed)
        return -1;
    buf[used] = '\0';
    return 0;
}

static int wait_for_text(const char *path, const char *needle, int timeout_ms)
{
    char buf[65536];

    for (int elapsed = 0; elapsed < timeout_ms; elapsed += 10)
    {
        if (read_file(path, buf, sizeof(buf)) == 0 && strstr(buf, needle))
            return 0;
        nap_ms(10);
    }
    return -1;
}

static int wait_for_exit(pid_t pid, int timeout_ms, int *status)
{
    for (int elapsed = 0; elapsed < timeout_ms; elapsed += 10)
    {
        pid_t result = waitpid(pid, status, WNOHANG);
        if (result == pid)
            return 0;
        if (result < 0)
            return -1;
        nap_ms(10);
    }
    return -1;
}

static void fixture_cleanup(fixture_t *fixture)
{
    if (fixture->daemon > 0)
    {
        kill(fixture->daemon, SIGKILL);
        waitpid(fixture->daemon, NULL, 0);
        fixture->daemon = -1;
    }
    unlink(fixture->socket_path);
    unlink(fixture->log_path);
    unlink(fixture->rotated_path);
    unlink(fixture->rc_path);
    if (fixture->dir[0] != '\0')
        rmdir(fixture->dir);
    if (active_fixture == fixture)
        active_fixture = NULL;
}

static int fixture_init(fixture_t *fixture)
{
    memset(fixture, 0, sizeof(*fixture));
    fixture->daemon = -1;
    active_fixture = fixture;
    snprintf(fixture->dir, sizeof(fixture->dir),
             "/tmp/tetrish-logd-stress-XXXXXX");
    if (mkdtemp(fixture->dir) == NULL)
        return -1;

    snprintf(fixture->rc_path, sizeof(fixture->rc_path), "%s/.tetrishrc",
             fixture->dir);
    snprintf(fixture->socket_path, sizeof(fixture->socket_path), "%s/log.sock",
             fixture->dir);
    snprintf(fixture->log_path, sizeof(fixture->log_path), "%s/current.log",
             fixture->dir);
    snprintf(fixture->rotated_path, sizeof(fixture->rotated_path),
             "%s/current.log.1", fixture->dir);

    FILE *rc = fopen(fixture->rc_path, "w");
    if (rc == NULL)
        return -1;
    int written = fprintf(rc,
                          "log_ipc = %s\n"
                          "log_path = %s\n"
                          "log_level = warn\n"
                          "log_summary_secs = 1\n",
                          fixture->socket_path, fixture->log_path);
    int close_result = fclose(rc);
    return written < 0 || close_result != 0 ? -1 : 0;
}

static int start_logd(fixture_t *fixture)
{
    unlink(fixture->socket_path);

    pid_t pid = fork();
    if (pid < 0)
        return -1;
    if (pid == 0)
    {
        setenv("TETRISH_ROOT", fixture->dir, 1);
        execl(LOGD_BIN, LOGD_BIN, (char *)NULL);
        _exit(127);
    }

    fixture->daemon = pid;
    if (wait_for_socket(fixture->socket_path, START_TIMEOUT_MS) != 0)
    {
        fixture_cleanup(fixture);
        return -1;
    }
    return 0;
}

static int stop_logd(fixture_t *fixture)
{
    int status;
    if (fixture->daemon <= 0 || kill(fixture->daemon, SIGTERM) != 0 ||
        wait_for_exit(fixture->daemon, STOP_TIMEOUT_MS, &status) != 0)
        return -1;
    fixture->daemon = -1;
    return WIFEXITED(status) && WEXITSTATUS(status) == 0 ? 0 : -1;
}

static const char *last_stopping_line(const char *buf)
{
    const char *last = NULL;
    const char *next = buf;

    while ((next = strstr(next, "tetrislogd stopping:")) != NULL)
    {
        last = next;
        next++;
    }
    return last;
}

static int read_stopping_stats(const char *buf, unsigned long *received,
                               unsigned long *filtered,
                               unsigned long *dropped)
{
    const char *line = last_stopping_line(buf);
    unsigned long malformed;
    unsigned long truncated;

    if (line == NULL)
        return -1;
    return sscanf(line,
                  "tetrislogd stopping: received=%lu filtered=%lu "
                  "malformed=%lu truncated=%lu dropped=%lu",
                  received, filtered, &malformed, &truncated, dropped) == 5
               ? 0
               : -1;
}

static int test_saturation_restart_rotation_and_shutdown(void)
{
    fixture_t fixture;
    unsigned long accepted_first = 0;
    unsigned long accepted_second = 0;
    unsigned long attempted_first = FLOOD_ATTEMPTS;
    char log[65536];

    CHECK(fixture_init(&fixture) == 0, "cannot create logger fixture");
    CHECK(start_logd(&fixture) == 0, "logger did not start");
    CHECK(log_open(fixture.socket_path) == 0, "producer could not connect");

    unsigned long drops_before = get_log_dropped();
    CHECK(kill(fixture.daemon, SIGSTOP) == 0, "could not pause logger");
    nap_ms(20);

    long began = now_ms();
    for (int i = 0; i < FLOOD_ATTEMPTS; i++)
    {
        if (log_send(LOG_INFO, "saturation-%d", i) == 0)
            accepted_first++;
    }
    long elapsed = now_ms() - began;
    unsigned long dropped = get_log_dropped() - drops_before;
    CHECK(elapsed < SEND_TIMEOUT_MS, "saturated sends blocked the producer");
    CHECK(accepted_first + dropped == FLOOD_ATTEMPTS,
          "attempts did not reconcile with accepted sends and drops");
    CHECK(dropped > 0, "logger receive queue did not saturate");

    CHECK(kill(fixture.daemon, SIGCONT) == 0, "could not resume logger");
    int reported = 0;
    for (int attempt = 0; attempt < SEND_TIMEOUT_MS / 10; attempt++)
    {
        attempted_first++;
        if (log_send(LOG_WARN, "saturation-drop-report") == 0)
        {
            accepted_first++;
            reported = 1;
            break;
        }
        nap_ms(10);
    }
    CHECK(reported, "producer never recovered after saturation");
    dropped = get_log_dropped() - drops_before;
    CHECK(accepted_first + dropped == attempted_first,
          "recovery attempts did not reconcile with accepted sends and drops");
    CHECK(wait_for_text(fixture.log_path, " in last ", SEND_TIMEOUT_MS) == 0,
          "logger did not emit a drop summary");
    CHECK(stop_logd(&fixture) == 0, "saturated logger did not shut down");
    CHECK(read_file(fixture.log_path, log, sizeof(log)) == 0,
          "cannot read saturated logger output");

    unsigned long received;
    unsigned long filtered;
    unsigned long daemon_dropped;
    CHECK(read_stopping_stats(log, &received, &filtered, &daemon_dropped) == 0,
          "saturated logger did not write final statistics");
    CHECK(received + filtered == accepted_first,
          "logger did not flush every accepted saturated send");
    CHECK(daemon_dropped == dropped,
          "logger drop count did not reconcile with producer count");

    /* Keep the producer open across a full logger restart. Its old datagram
     * peer is gone, so this succeeding send proves reconnect stays transparent
     * to the game-facing caller. */
    CHECK(start_logd(&fixture) == 0, "logger did not restart");
    CHECK(log_send(LOG_WARN, "restart-producer-survived") == 0,
          "producer failed after logger restart");
    accepted_second++;
    CHECK(wait_for_text(fixture.log_path, "restart-producer-survived",
                        SEND_TIMEOUT_MS) == 0,
          "restart producer record was not written");

    CHECK(rename(fixture.log_path, fixture.rotated_path) == 0,
          "could not rotate logger file");
    CHECK(kill(fixture.daemon, SIGHUP) == 0, "could not request log rotation");
    CHECK(wait_for_text(fixture.log_path, "log file reopened (SIGHUP)",
                        SEND_TIMEOUT_MS) == 0,
          "logger did not reopen the rotated file");

    for (int i = 0; i < POST_ROTATION_RECORDS; i++)
    {
        char message[64];
        snprintf(message, sizeof(message), "after-rotation-%d", i);
        CHECK(log_send(LOG_WARN, "%s", message) == 0,
              "producer failed during rotation");
        accepted_second++;
    }

    CHECK(stop_logd(&fixture) == 0,
          "logger did not drain and exit after SIGTERM");
    CHECK(read_file(fixture.log_path, log, sizeof(log)) == 0,
          "cannot read rotated logger output");
    CHECK(strstr(log, "restart-producer-survived") == NULL,
          "pre-rotation record leaked into the new log");
    for (int i = 0; i < POST_ROTATION_RECORDS; i++)
    {
        char message[64];
        snprintf(message, sizeof(message), "after-rotation-%d", i);
        CHECK(strstr(log, message) != NULL,
              "shutdown failed to flush a post-rotation record");
    }
    CHECK(read_stopping_stats(log, &received, &filtered, &daemon_dropped) == 0,
          "rotated logger did not write final statistics");
    CHECK(received + filtered == accepted_second,
          "rotated logger did not account for every accepted send");
    CHECK(read_file(fixture.rotated_path, log, sizeof(log)) == 0,
          "cannot read rotated-away logger output");
    CHECK(strstr(log, "restart-producer-survived") != NULL,
          "pre-rotation record was absent from old log");
    CHECK(strstr(log, "after-rotation-") == NULL,
          "post-rotation record appeared in old log");

    began = now_ms();
    CHECK(log_send(LOG_WARN, "after-logger-shutdown") == -1,
          "producer unexpectedly sent after logger shutdown");
    CHECK(now_ms() - began < SEND_TIMEOUT_MS,
          "producer blocked after logger shutdown");
    fixture_cleanup(&fixture);
    return 0;
}

static void run(const char *name, int (*test)(void))
{
    tests_run++;
    int result = test();
    if (active_fixture != NULL)
        fixture_cleanup(active_fixture);
    if (result == 0)
        test_output_pass(name);
    else
    {
        tests_failed++;
        test_output_fail(name);
    }
}

int main(void)
{
    test_output_begin("test_logd_stress");
    struct stat st;
    if (stat(LOGD_BIN, &st) != 0)
    {
        test_output_failure_detail("bin/tetrislogd is not built", __FILE__,
                                   __LINE__);
        test_output_fail("logger binary is built");
        test_output_summary(1, 1, 0);
        return 1;
    }

    run("saturation, restart, rotation, and shutdown",
        test_saturation_restart_rotation_and_shutdown);
    test_output_summary(tests_run, tests_failed, 0);
    return tests_failed == 0 ? 0 : 1;
}
