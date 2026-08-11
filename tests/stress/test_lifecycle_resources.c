/* Repeated real-process lifecycle checks for tetriSH services. */

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdio.h>
#include "test_output.h"
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define CYCLES 6
#define START_TIMEOUT_MS 5000
#define STOP_TIMEOUT_MS 5000
#define RSS_TOLERANCE_KB 4096

typedef struct
{
    char root[PATH_MAX];
    char rc_path[PATH_MAX];
    char socket_path[PATH_MAX];
    char ctl_path[PATH_MAX];
    char db_socket_path[PATH_MAX];
    char db_lock_path[PATH_MAX];
    char log_path[PATH_MAX];
    pid_t logd;
    pid_t tetrisd;
    pid_t runner;
    int port;
} fixture_t;

typedef struct
{
    int initialized;
    int fds;
    int threads;
    long rss_kb;
    int high_rss_cycles;
} resource_baseline_t;

static char g_self[PATH_MAX];
static char g_root[PATH_MAX];
static char g_tetrisdb[PATH_MAX];
static char g_tetrisd[PATH_MAX];
static char g_tetrislogd[PATH_MAX];
static int tests_run;
static int tests_failed;
static volatile sig_atomic_t fake_runner_stop;
static volatile sig_atomic_t fake_runner_fd = -1;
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

static void nap_ms(int milliseconds)
{
    struct timespec pause = {.tv_sec = milliseconds / 1000,
                             .tv_nsec =
                                 (long)(milliseconds % 1000) * 1000000L};
    nanosleep(&pause, NULL);
}

static int wait_for_path(const char *path, int timeout_ms, int socket_only)
{
    struct stat st;
    for (int elapsed = 0; elapsed < timeout_ms; elapsed += 10)
    {
        if (lstat(path, &st) == 0 && (!socket_only || S_ISSOCK(st.st_mode)))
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

static int reserve_port(void)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
        return -1;
    struct sockaddr_in addr = {.sin_family = AF_INET,
                               .sin_addr.s_addr = htonl(INADDR_LOOPBACK),
                               .sin_port = 0};
    socklen_t len = sizeof(addr);
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0 ||
        getsockname(fd, (struct sockaddr *)&addr, &len) != 0)
    {
        close(fd);
        return -1;
    }
    int port = ntohs(addr.sin_port);
    close(fd);
    return port;
}

static int command_line_count(const char *command)
{
    FILE *stream = popen(command, "r");
    if (stream == NULL)
        return -1;

    int count = 0;
    char line[1024];
    while (fgets(line, sizeof(line), stream) != NULL)
        count++;
    return pclose(stream) == 0 ? count : -1;
}

static int process_fd_count(pid_t pid)
{
    char command[64];
    snprintf(command, sizeof(command), "lsof -p %ld", (long)pid);
    int lines = command_line_count(command);
    return lines > 0 ? lines - 1 : -1; /* lsof's first line is its header. */
}

static int process_thread_count(pid_t pid)
{
#ifdef __APPLE__
    char command[96];
    snprintf(command, sizeof(command), "top -l 1 -pid %ld -stats pid,threads",
             (long)pid);
    FILE *stream = popen(command, "r");
    if (stream == NULL)
        return -1;

    int threads = -1;
    char line[1024];
    while (fgets(line, sizeof(line), stream) != NULL)
    {
        long found_pid;
        int found_threads;
        if (sscanf(line, "%ld %d", &found_pid, &found_threads) == 2 &&
            found_pid == (long)pid)
        {
            threads = found_threads;
            break;
        }
    }
    int status = pclose(stream);
    return status == 0 ? threads : -1;
#else
    char command[64];
    snprintf(command, sizeof(command), "ps -o nlwp= -p %ld", (long)pid);
    FILE *stream = popen(command, "r");
    if (stream == NULL)
        return -1;
    int threads = -1;
    if (fscanf(stream, "%d", &threads) != 1)
        threads = -1;
    int status = pclose(stream);
    return status == 0 ? threads : -1;
#endif
}

static long process_rss_kb(pid_t pid)
{
    char command[64];
    snprintf(command, sizeof(command), "ps -o rss= -p %ld", (long)pid);
    FILE *stream = popen(command, "r");
    if (stream == NULL)
        return -1;
    long rss = -1;
    if (fscanf(stream, "%ld", &rss) != 1)
        rss = -1;
    int status = pclose(stream);
    return status == 0 ? rss : -1;
}

static int check_resources(resource_baseline_t *baseline, const char *owner,
                           pid_t pid, int cycle)
{
    int fds = process_fd_count(pid);
    int threads = process_thread_count(pid);
    long rss = process_rss_kb(pid);
    if (fds < 0 || threads < 0 || rss < 0)
    {
        test_output_failure_detailf(__FILE__, __LINE__,
                                    "resource=measurement owner=%s cycle=%d "
                                    "pid=%ld",
                                    owner, cycle, (long)pid);
        return -1;
    }

    if (!baseline->initialized)
    {
        baseline->initialized = 1;
        baseline->fds = fds;
        baseline->threads = threads;
        baseline->rss_kb = rss;
        return 0;
    }
    if (fds != baseline->fds)
    {
        test_output_failure_detailf(__FILE__, __LINE__,
                                    "resource=descriptors owner=%s "
                                    "baseline=%d observed=%d cycle=%d pid=%ld",
                                    owner, baseline->fds, fds, cycle,
                                    (long)pid);
        return -1;
    }
    if (threads != baseline->threads)
    {
        test_output_failure_detailf(__FILE__, __LINE__,
                                    "resource=threads owner=%s baseline=%d "
                                    "observed=%d cycle=%d pid=%ld",
                                    owner, baseline->threads, threads, cycle,
                                    (long)pid);
        return -1;
    }

    if (rss > baseline->rss_kb + RSS_TOLERANCE_KB)
        baseline->high_rss_cycles++;
    else
        baseline->high_rss_cycles = 0;
    if (baseline->high_rss_cycles >= 3)
    {
        test_output_failure_detailf(
            __FILE__, __LINE__,
            "resource=rss_kb owner=%s baseline=%ld observed=%ld cycle=%d "
            "pid=%ld tolerance_kb=%d",
            owner, baseline->rss_kb, rss, cycle, (long)pid, RSS_TOLERANCE_KB);
        return -1;
    }
    return 0;
}

static int process_is_gone(pid_t pid)
{
    return kill(pid, 0) != 0 && errno == ESRCH;
}

static int make_dir(const char *path)
{
    return mkdir(path, 0700) == 0 ? 0 : -1;
}

static void fixture_cleanup(fixture_t *fixture)
{
    if (fixture->tetrisd > 0)
    {
        kill(fixture->tetrisd, SIGKILL);
        waitpid(fixture->tetrisd, NULL, 0);
        fixture->tetrisd = -1;
    }
    if (fixture->logd > 0)
    {
        kill(fixture->logd, SIGKILL);
        waitpid(fixture->logd, NULL, 0);
        fixture->logd = -1;
    }
    if (fixture->runner > 0 && !process_is_gone(fixture->runner))
    {
        kill(fixture->runner, SIGKILL);
        for (int elapsed = 0; elapsed < STOP_TIMEOUT_MS; elapsed += 10)
        {
            if (process_is_gone(fixture->runner))
                break;
            nap_ms(10);
        }
    }

    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/auth/cacsertificate.crt", fixture->root);
    unlink(path);
    snprintf(path, sizeof(path), "%s/auth/server_signed.crt", fixture->root);
    unlink(path);
    snprintf(path, sizeof(path), "%s/auth/private_key.pem", fixture->root);
    unlink(path);
    snprintf(path, sizeof(path), "%s/auth/jwt_secret", fixture->root);
    unlink(path);
    snprintf(path, sizeof(path), "%s/bin", fixture->root);
    unlink(path);
    unlink(fixture->socket_path);
    unlink(fixture->ctl_path);
    unlink(fixture->db_socket_path);
    unlink(fixture->db_lock_path);
    unlink(fixture->log_path);
    unlink(fixture->rc_path);
    snprintf(path, sizeof(path), "%s/fake.jar", fixture->root);
    unlink(path);
    snprintf(path, sizeof(path), "%s/var/db/catalog.txt", fixture->root);
    unlink(path);
    snprintf(path, sizeof(path), "%s/var/db/user.dat", fixture->root);
    unlink(path);
    snprintf(path, sizeof(path), "%s/var/db/history.dat", fixture->root);
    unlink(path);
    snprintf(path, sizeof(path), "%s/var/log/tetrisdb.err", fixture->root);
    unlink(path);
    snprintf(path, sizeof(path), "%s/var/db", fixture->root);
    rmdir(path);
    snprintf(path, sizeof(path), "%s/var/log", fixture->root);
    rmdir(path);
    snprintf(path, sizeof(path), "%s/var/run", fixture->root);
    rmdir(path);
    snprintf(path, sizeof(path), "%s/var", fixture->root);
    rmdir(path);
    snprintf(path, sizeof(path), "%s/auth", fixture->root);
    rmdir(path);
    rmdir(fixture->root);
    if (active_fixture == fixture)
        active_fixture = NULL;
}

static int fixture_init(fixture_t *fixture)
{
    memset(fixture, 0, sizeof(*fixture));
    fixture->logd = -1;
    fixture->tetrisd = -1;
    fixture->runner = -1;
    active_fixture = fixture;
    snprintf(fixture->root, sizeof(fixture->root),
             "/tmp/tetrish-lifecycle-XXXXXX");
    if (mkdtemp(fixture->root) == NULL)
        return -1;

    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/auth", fixture->root);
    if (make_dir(path) != 0)
        return -1;
    snprintf(path, sizeof(path), "%s/var", fixture->root);
    if (make_dir(path) != 0)
        return -1;
    snprintf(path, sizeof(path), "%s/var/log", fixture->root);
    if (make_dir(path) != 0)
        return -1;
    snprintf(path, sizeof(path), "%s/var/run", fixture->root);
    if (make_dir(path) != 0)
        return -1;

    snprintf(path, sizeof(path), "%s/bin", fixture->root);
    char repo_bin[PATH_MAX];
    snprintf(repo_bin, sizeof(repo_bin), "%s/bin", g_root);
    char repo_auth[PATH_MAX];
    snprintf(repo_auth, sizeof(repo_auth), "%s/auth", g_root);
    if (symlink(repo_bin, path) != 0)
        return -1;

    static const char *const auth_files[] = {
        "cacsertificate.crt", "server_signed.crt", "private_key.pem",
    };
    for (size_t i = 0; i < sizeof(auth_files) / sizeof(auth_files[0]); i++)
    {
        char source[PATH_MAX];
        char target[PATH_MAX];
        snprintf(source, sizeof(source), "%s/%s", repo_auth, auth_files[i]);
        snprintf(target, sizeof(target), "%s/auth/%s", fixture->root,
                 auth_files[i]);
        if (symlink(source, target) != 0)
            return -1;
    }

    snprintf(fixture->rc_path, sizeof(fixture->rc_path), "%s/.tetrishrc",
             fixture->root);
    snprintf(fixture->socket_path, sizeof(fixture->socket_path),
             "%s/var/run/tetrislogd.sock", fixture->root);
    snprintf(fixture->ctl_path, sizeof(fixture->ctl_path),
             "%s/var/run/tetrisd.ctl", fixture->root);
    snprintf(fixture->db_socket_path, sizeof(fixture->db_socket_path),
             "%s/var/run/tetrisdb.sock", fixture->root);
    snprintf(fixture->db_lock_path, sizeof(fixture->db_lock_path),
             "%s/var/db/.runner.lock", fixture->root);
    snprintf(fixture->log_path, sizeof(fixture->log_path),
             "%s/var/log/tetrisd.log", fixture->root);
    fixture->port = reserve_port();
    if (fixture->port < 0)
        return -1;

    char jar[PATH_MAX];
    snprintf(jar, sizeof(jar), "%s/fake.jar", fixture->root);
    int jar_fd = open(jar, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (jar_fd < 0 || write(jar_fd, "fake\n", 5) != 5 || close(jar_fd) != 0)
        return -1;

    FILE *rc = fopen(fixture->rc_path, "w");
    if (rc == NULL)
        return -1;
    int written = fprintf(rc,
                          "listen_port = %d\n"
                          "ctl_ipc = %s\n"
                          "log_ipc = %s\n"
                          "log_path = %s\n"
                          "log_level = warn\n"
                          "db_dir = %s/var/db\n"
                          "db_ipc = %s\n"
                          "db_jar = %s\n"
                          "db_java = %s\n"
                          "db_err_path = %s/var/log/tetrisdb.err\n"
                          "cert_path = auth/server_signed.crt\n"
                          "key_path = auth/private_key.pem\n",
                          fixture->port, fixture->ctl_path, fixture->socket_path,
                          fixture->log_path, fixture->root,
                          fixture->db_socket_path, jar, g_self, fixture->root);
    int close_result = fclose(rc);
    return written < 0 || close_result != 0 ? -1 : 0;
}

static int start_process(const char *path, const fixture_t *fixture,
                         pid_t *pid)
{
    *pid = fork();
    if (*pid < 0)
        return -1;
    if (*pid == 0)
    {
        int nullfd = -1;
        if (getenv("TETRISH_TEST_VERBOSE") == NULL)
            nullfd = open("/dev/null", O_RDWR);
        if (nullfd >= 0)
        {
            dup2(nullfd, STDOUT_FILENO);
            dup2(nullfd, STDERR_FILENO);
        }
        setenv("TETRISH_ROOT", fixture->root, 1);
        chdir(fixture->root);
        execl(path, path, (char *)NULL);
        _exit(127);
    }
    return 0;
}

static int stop_process(pid_t *pid)
{
    int status;
    if (*pid <= 0 || kill(*pid, SIGTERM) != 0 ||
        wait_for_exit(*pid, STOP_TIMEOUT_MS, &status) != 0)
        return -1;
    *pid = -1;
    return WIFEXITED(status) && WEXITSTATUS(status) == 0 ? 0 : -1;
}

static int run_tetrisdb(const fixture_t *fixture, const char *verb)
{
    pid_t pid = fork();
    if (pid < 0)
        return -1;
    if (pid == 0)
    {
        int nullfd = -1;
        if (getenv("TETRISH_TEST_VERBOSE") == NULL)
            nullfd = open("/dev/null", O_RDWR);
        if (nullfd >= 0)
        {
            dup2(nullfd, STDOUT_FILENO);
            dup2(nullfd, STDERR_FILENO);
        }
        setenv("TETRISH_ROOT", fixture->root, 1);
        chdir(fixture->root);
        execl(g_tetrisdb, g_tetrisdb, verb, (char *)NULL);
        _exit(127);
    }
    int status;
    if (wait_for_exit(pid, STOP_TIMEOUT_MS, &status) != 0)
        return -1;
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

static int read_runner_pid(const fixture_t *fixture, pid_t *pid)
{
    FILE *lock = fopen(fixture->db_lock_path, "r");
    long value;
    int scanned = lock != NULL ? fscanf(lock, "%ld", &value) : 0;
    if (lock != NULL)
        fclose(lock);
    if (scanned != 1 || value <= 1 || value > INT_MAX)
        return -1;
    *pid = (pid_t)value;
    return 0;
}

static int connect_and_close(int port)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
        return -1;
    struct sockaddr_in addr = {.sin_family = AF_INET,
                               .sin_addr.s_addr = htonl(INADDR_LOOPBACK),
                               .sin_port = htons((unsigned short)port)};
    int result = connect(fd, (struct sockaddr *)&addr, sizeof(addr));
    close(fd);
    return result;
}

static int wait_for_fd_baseline(pid_t pid, int baseline)
{
    for (int elapsed = 0; elapsed < START_TIMEOUT_MS; elapsed += 20)
    {
        if (process_fd_count(pid) == baseline)
            return 0;
        nap_ms(20);
    }
    return -1;
}

static void fake_runner_on_term(int sig)
{
    (void)sig;
    fake_runner_stop = 1;
    if (fake_runner_fd >= 0)
        close((int)fake_runner_fd);
}

static int run_fake_runner(int argc, char **argv)
{
    if (argc < 6)
        return 2;
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", argv[5]);

    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0 || bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0 ||
        listen(fd, 8) != 0)
        return 3;

    struct sigaction action;
    memset(&action, 0, sizeof(action));
    action.sa_handler = fake_runner_on_term;
    sigemptyset(&action.sa_mask);
    sigaction(SIGTERM, &action, NULL);

    fake_runner_stop = 0;
    fake_runner_fd = fd;
    while (!fake_runner_stop)
    {
        int client = accept(fd, NULL, NULL);
        if (client >= 0)
            close(client);
        else if (errno != EINTR)
            break;
    }
    fake_runner_fd = -1;
    close(fd);
    unlink(argv[5]);
    return 0;
}

static int test_repeated_lifecycle_resources(void)
{
    resource_baseline_t logd = {0};
    resource_baseline_t server = {0};
    resource_baseline_t runner = {0};
    int self_fds = process_fd_count(getpid());
    CHECK(self_fds >= 0, "cannot measure test-process descriptors");

    for (int cycle = 1; cycle <= CYCLES; cycle++)
    {
        fixture_t fixture;
        CHECK(fixture_init(&fixture) == 0, "cannot create isolated lifecycle fixture");
        CHECK(start_process(g_tetrislogd, &fixture, &fixture.logd) == 0,
              "cannot start logger");
        CHECK(wait_for_path(fixture.socket_path, START_TIMEOUT_MS, 1) == 0,
              "logger socket did not appear");
        CHECK(run_tetrisdb(&fixture, "start") == 0,
              "database runner did not start");
        CHECK(read_runner_pid(&fixture, &fixture.runner) == 0,
              "database runner pid was not recorded");
        CHECK(wait_for_path(fixture.db_socket_path, START_TIMEOUT_MS, 1) == 0,
              "database runner socket did not appear");
        CHECK(start_process(g_tetrisd, &fixture, &fixture.tetrisd) == 0,
              "cannot start game server");
        CHECK(wait_for_path(fixture.ctl_path, START_TIMEOUT_MS, 1) == 0,
              "game-server control socket did not appear");

        CHECK(check_resources(&logd, "tetrislogd", fixture.logd, cycle) == 0,
              "logger resources drifted");
        CHECK(check_resources(&runner, "tetrisdb-runner", fixture.runner,
                              cycle) == 0,
              "database-runner resources drifted");
        CHECK(check_resources(&server, "tetrisd", fixture.tetrisd, cycle) == 0,
              "game-server resources drifted");
        int server_fds = process_fd_count(fixture.tetrisd);
        CHECK(server_fds >= 0, "cannot capture game-server descriptor baseline");

        CHECK(connect_and_close(fixture.port) == 0,
              "representative client could not connect");
        CHECK(wait_for_fd_baseline(fixture.tetrisd, server_fds) == 0,
              "client disconnect leaked a game-server descriptor or child");

        pid_t logd_pid = fixture.logd;
        pid_t server_pid = fixture.tetrisd;
        pid_t runner_pid = fixture.runner;
        CHECK(stop_process(&fixture.tetrisd) == 0,
              "game server did not stop within deadline");
        CHECK(run_tetrisdb(&fixture, "stop") == 0,
              "database runner did not stop within deadline");
        CHECK(stop_process(&fixture.logd) == 0,
              "logger did not stop within deadline");
        CHECK(process_is_gone(server_pid), "game-server process leaked");
        CHECK(process_is_gone(runner_pid), "database-runner process leaked");
        CHECK(process_is_gone(logd_pid), "logger process leaked");
        fixture.runner = -1;
        fixture_cleanup(&fixture);
        CHECK(access(fixture.root, F_OK) != 0,
              "temporary IPC or database artifacts leaked");
        int observed_self_fds = process_fd_count(getpid());
        if (observed_self_fds != self_fds)
        {
            test_output_failure_detailf(
                __FILE__, __LINE__,
                "resource=descriptors owner=test baseline=%d observed=%d "
                "cycle=%d pid=%ld",
                self_fds, observed_self_fds, cycle, (long)getpid());
            return -1;
        }
        errno = 0;
        CHECK(waitpid(-1, NULL, WNOHANG) == -1 && errno == ECHILD,
              "a child process was not reaped");
    }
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

static int setup_paths(const char *argv0)
{
    if (realpath(argv0, g_self) == NULL)
        return -1;
    char root[PATH_MAX];
    snprintf(root, sizeof(root), "%s", g_self);
    char *slash = strrchr(root, '/');
    if (slash == NULL)
        return -1;
    *slash = '\0'; /* test name */
    slash = strrchr(root, '/');
    if (slash == NULL)
        return -1;
    *slash = '\0'; /* tests */
    slash = strrchr(root, '/');
    if (slash == NULL)
        return -1;
    *slash = '\0'; /* bin */
    snprintf(g_root, sizeof(g_root), "%s", root);
    snprintf(g_tetrisdb, sizeof(g_tetrisdb), "%s/bin/tetrisdb", root);
    snprintf(g_tetrisd, sizeof(g_tetrisd), "%s/bin/tetrisd", root);
    snprintf(g_tetrislogd, sizeof(g_tetrislogd), "%s/bin/tetrislogd", root);
    return access(g_tetrisdb, X_OK) == 0 && access(g_tetrisd, X_OK) == 0 &&
                   access(g_tetrislogd, X_OK) == 0
               ? 0
               : -1;
}

int main(int argc, char **argv)
{
    if (argc == 2 && strcmp(argv[1], "-version") == 0)
        return 0;
    if (argc >= 4 && strcmp(argv[1], "-cp") == 0 &&
        strcmp(argv[3], "simpledb.SocketRunner") == 0)
        return run_fake_runner(argc, argv);

    test_output_begin("test_lifecycle_resources");
    if (setup_paths(argv[0]) != 0)
    {
        test_output_failure_detail(
            "cannot locate runtime binaries from test executable path", __FILE__,
            __LINE__);
        test_output_fail("runtime binaries are built");
        test_output_summary(1, 1, 0);
        return 1;
    }
    run("repeated lifecycle returns resources to baseline",
        test_repeated_lifecycle_resources);
    test_output_summary(tests_run, tests_failed, 0);
    return tests_failed == 0 ? 0 : 1;
}
