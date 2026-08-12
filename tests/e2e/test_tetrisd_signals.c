/* Production signal contract for tetrisd, its control socket, and sessions. */

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "test_output.h"
#include "tetrisctl/ctl_client.h"
#include "tetrisu/client.h"

#define START_TIMEOUT_MS 3000
#define SIGNAL_TIMEOUT_MS 3000
#define MAX_CLIENTS 3

typedef struct
{
    char dir[PATH_MAX];
    char rc_path[PATH_MAX];
    char ctl_path[PATH_MAX];
    char log_socket[PATH_MAX];
    char log_path[PATH_MAX];
    char bin_link[PATH_MAX];
    char auth_link[PATH_MAX];
    char tetrisd[PATH_MAX];
    char logd[PATH_MAX];
    char ca_path[PATH_MAX];
    int port;
    pid_t daemon;
    pid_t logger;
} Fixture;

static int tests_run;
static int tests_failed;
static Fixture *active_fixture;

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
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return now.tv_sec * 1000L + now.tv_nsec / 1000000L;
}

static void pause_ms(int milliseconds)
{
    struct timespec delay = {.tv_sec = milliseconds / 1000,
                             .tv_nsec = (long)(milliseconds % 1000) * 1000000L};
    nanosleep(&delay, NULL);
}

static int reserve_port(void)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
        return -1;
    struct sockaddr_in addr = {.sin_family = AF_INET,
                               .sin_addr.s_addr = htonl(INADDR_LOOPBACK),
                               .sin_port = 0};
    socklen_t len = sizeof addr;
    if (bind(fd, (struct sockaddr *)&addr, sizeof addr) != 0 ||
        getsockname(fd, (struct sockaddr *)&addr, &len) != 0)
    {
        close(fd);
        return -1;
    }
    int port = ntohs(addr.sin_port);
    close(fd);
    return port;
}

static int wait_for_socket(const char *path, long deadline)
{
    struct stat st;
    while (now_ms() < deadline)
    {
        if (lstat(path, &st) == 0 && S_ISSOCK(st.st_mode))
            return 0;
        pause_ms(10);
    }
    return -1;
}

static int write_config(const Fixture *fixture, int port)
{
    FILE *rc = fopen(fixture->rc_path, "w");
    if (rc == NULL)
        return -1;
    int written = fprintf(
        rc,
        "listen_port = %d\nctl_ipc = %s\nlog_ipc = %s\nlog_path = %s\n"
        "log_level = debug\nlog_db = off\nauth_pbkdf2_iters = 1\n"
        "cert_path = auth/server_signed.crt\nkey_path = auth/private_key.pem\n",
        port, fixture->ctl_path, fixture->log_socket, fixture->log_path);
    int close_result = fclose(rc);
    return written < 0 || close_result != 0 ? -1 : 0;
}

static void stop_child(pid_t *pid)
{
    if (*pid > 0)
    {
        (void)kill(*pid, SIGTERM);
        while (waitpid(*pid, NULL, 0) < 0 && errno == EINTR)
            ;
        *pid = -1;
    }
}

static void fixture_cleanup(Fixture *fixture)
{
    stop_child(&fixture->daemon);
    stop_child(&fixture->logger);
    unlink(fixture->ctl_path);
    unlink(fixture->log_socket);
    unlink(fixture->log_path);
    unlink(fixture->rc_path);
    unlink(fixture->bin_link);
    unlink(fixture->auth_link);
    rmdir(fixture->dir);
    if (active_fixture == fixture)
        active_fixture = NULL;
}

static int fixture_start(Fixture *fixture)
{
    char root[PATH_MAX], root_bin[PATH_MAX], root_auth[PATH_MAX];
    memset(fixture, 0, sizeof *fixture);
    fixture->daemon = -1;
    fixture->logger = -1;
    active_fixture = fixture;
    fixture->port = reserve_port();
    snprintf(fixture->dir, sizeof fixture->dir, "/tmp/tetrish-signals-XXXXXX");
    if (fixture->port < 0 || getcwd(root, sizeof root) == NULL ||
        mkdtemp(fixture->dir) == NULL)
        return -1;

    snprintf(fixture->rc_path, sizeof fixture->rc_path, "%s/.tetrishrc",
             fixture->dir);
    snprintf(fixture->ctl_path, sizeof fixture->ctl_path, "%s/tetrisd.ctl",
             fixture->dir);
    snprintf(fixture->log_socket, sizeof fixture->log_socket, "%s/log.sock",
             fixture->dir);
    snprintf(fixture->log_path, sizeof fixture->log_path, "%s/tetrisd.log",
             fixture->dir);
    snprintf(fixture->bin_link, sizeof fixture->bin_link, "%s/bin", fixture->dir);
    snprintf(fixture->auth_link, sizeof fixture->auth_link, "%s/auth", fixture->dir);
    snprintf(fixture->tetrisd, sizeof fixture->tetrisd, "%s/bin/tetrisd", root);
    snprintf(fixture->logd, sizeof fixture->logd, "%s/bin/tetrislogd", root);
    snprintf(fixture->ca_path, sizeof fixture->ca_path,
             "%s/auth/cacsertificate.crt", root);
    snprintf(root_bin, sizeof root_bin, "%s/bin", root);
    snprintf(root_auth, sizeof root_auth, "%s/auth", root);
    if (symlink(root_bin, fixture->bin_link) != 0 ||
        symlink(root_auth, fixture->auth_link) != 0 ||
        write_config(fixture, fixture->port) != 0)
        goto fail;

    fixture->logger = fork();
    if (fixture->logger == 0)
    {
        setenv("TETRISH_ROOT", fixture->dir, 1);
        execl(fixture->logd, "tetrislogd", (char *)NULL);
        _exit(127);
    }
    if (fixture->logger < 0 ||
        wait_for_socket(fixture->log_socket, now_ms() + START_TIMEOUT_MS) != 0)
        goto fail;

    fixture->daemon = fork();
    if (fixture->daemon == 0)
    {
        setenv("TETRISH_ROOT", fixture->dir, 1);
        execl(fixture->tetrisd, "tetrisd", (char *)NULL);
        _exit(127);
    }
    if (fixture->daemon < 0 ||
        wait_for_socket(fixture->ctl_path, now_ms() + START_TIMEOUT_MS) != 0)
        goto fail;
    return 0;

fail:
    fixture_cleanup(fixture);
    return -1;
}

static int control_status(const Fixture *fixture, char *body, size_t cap)
{
    return ctl_request(fixture->ctl_path, "STATUS", "/", SIGNAL_TIMEOUT_MS,
                       body, cap);
}

/* Raw peers deliberately stop before the encrypted session is established.
 * They control TCP byte boundaries without duplicating libtetrissh. */
static int raw_connect(const Fixture *fixture)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
        return -1;
    struct sockaddr_in addr = {.sin_family = AF_INET,
                               .sin_addr.s_addr = htonl(INADDR_LOOPBACK),
                               .sin_port = htons((unsigned short)fixture->port)};
    if (connect(fd, (struct sockaddr *)&addr, sizeof addr) != 0)
    {
        close(fd);
        return -1;
    }
    return fd;
}

static int send_one_byte_at_a_time(int fd, const uint8_t *bytes, size_t count,
                                   int delay_ms)
{
    for (size_t i = 0; i < count; i++)
    {
        if (write(fd, bytes + i, 1) != 1)
            return -1;
        pause_ms(delay_ms);
    }
    return 0;
}

static int service_until(Client clients[], int count, bool want_auth,
                         bool want_join, bool want_game, long deadline)
{
    bool authed[MAX_CLIENTS] = {false};
    bool joined[MAX_CLIENTS] = {false};
    bool playing[MAX_CLIENTS] = {false};
    while (now_ms() < deadline)
    {
        struct pollfd fds[MAX_CLIENTS];
        for (int i = 0; i < count; i++)
        {
            fds[i].fd = client_fd(&clients[i]);
            fds[i].events = POLLIN;
            fds[i].revents = 0;
        }
        if (poll(fds, (nfds_t)count, 10) < 0)
            return -1;
        bool complete = true;
        for (int i = 0; i < count; i++)
        {
            if (fds[i].revents & (POLLIN | POLLHUP | POLLERR))
            {
                ClientEvent event = client_service(&clients[i]);
                if (event == CLI_EV_DISCONNECT || event == CLI_EV_REJECT)
                    return -1;
                authed[i] = authed[i] || event == CLI_EV_AUTH_OK;
                joined[i] = joined[i] ||
                            (event == CLI_EV_SESSION && clients[i].have_session);
                playing[i] = playing[i] || event == CLI_EV_GAME;
            }
            if ((want_auth && !authed[i]) || (want_join && !joined[i]) ||
                (want_game && !playing[i]))
                complete = false;
        }
        if (complete)
            return 0;
    }
    return -1;
}

static int connect_guest(Client *client, const Fixture *fixture, long deadline)
{
    if (client_connect(client, "127.0.0.1", fixture->port, fixture->ca_path) !=
            0 ||
        client_guest(client) != 0)
        return -1;
    return service_until(client, 1, true, false, false, deadline);
}

static int start_active_game(const Fixture *fixture, Client clients[])
{
    long deadline = now_ms() + START_TIMEOUT_MS;
    if (connect_guest(&clients[0], fixture, deadline) != 0 ||
        connect_guest(&clients[1], fixture, deadline) != 0 ||
        client_join(&clients[0], 27) != 0 || client_join(&clients[1], 27) != 0 ||
        service_until(clients, 2, false, true, false, deadline) != 0 ||
        client_start(&clients[0]) != 0 ||
        service_until(clients, 2, false, false, true, deadline) != 0)
        return -1;
    return 0;
}

static int read_file(const char *path, char *out, size_t cap)
{
    FILE *file = fopen(path, "r");
    if (file == NULL)
        return -1;
    size_t used = fread(out, 1, cap - 1, file);
    int failed = ferror(file);
    fclose(file);
    out[used] = '\0';
    return failed ? -1 : 0;
}

static int wait_for_snapshot_log(const Fixture *fixture, long deadline)
{
    char log[65536];
    while (now_ms() < deadline)
    {
        if (read_file(fixture->log_path, log, sizeof log) == 0)
        {
            for (const char *line = log; line != NULL;)
            {
                const char *end = strchr(line, '\n');
                size_t len = end ? (size_t)(end - line) : strlen(line);
                if (strstr(line, "operation=state_snapshot") != NULL &&
                    strstr(line, "sessions=2") != NULL &&
                    strstr(line, "rooms=1") != NULL &&
                    strstr(line, "players=2") != NULL &&
                    strstr(line, "operation=state_snapshot") < line + len &&
                    strstr(line, "sessions=2") < line + len &&
                    strstr(line, "rooms=1") < line + len &&
                    strstr(line, "players=2") < line + len)
                    return 0;
                line = end ? end + 1 : NULL;
            }
        }
        pause_ms(10);
    }
    return -1;
}

static int test_valid_reload_keeps_active_sessions(void)
{
    static Fixture fixture;
    Client clients[2] = {0};
    Client newcomer = {0};
    char body[1024];
    int new_port = -1;
    int result = -1;

    CHECK(fixture_start(&fixture) == 0, "cannot start tetrisd and tetrislogd");
    CHECK(start_active_game(&fixture, clients) == 0,
          "cannot establish active game before reload");
    new_port = reserve_port();
    CHECK(new_port > 0 && write_config(&fixture, new_port) == 0,
          "cannot write valid reload configuration");
    CHECK(kill(fixture.daemon, SIGHUP) == 0, "cannot send SIGHUP");
    CHECK(control_status(&fixture, body, sizeof body) == 200,
          "valid SIGHUP stopped the control plane");
    CHECK(client_move(&clients[0], 1) == 0 &&
              service_until(clients, 2, false, false, true,
                            now_ms() + SIGNAL_TIMEOUT_MS) == 0,
          "valid SIGHUP disconnected active clients");
    fixture.port = new_port;
    CHECK(connect_guest(&newcomer, &fixture, now_ms() + SIGNAL_TIMEOUT_MS) == 0,
          "valid SIGHUP did not replace the listener");
    result = 0;

    client_disconnect(&newcomer);
    for (int i = 0; i < 2; i++)
        client_disconnect(&clients[i]);
    fixture_cleanup(&fixture);
    return result;
}

static int test_invalid_reload_preserves_old_service(void)
{
    static Fixture fixture;
    Client clients[2] = {0};
    char body[1024];
    int result = -1;

    CHECK(fixture_start(&fixture) == 0, "cannot start tetrisd and tetrislogd");
    CHECK(start_active_game(&fixture, clients) == 0,
          "cannot establish active game before invalid reload");
    FILE *rc = fopen(fixture.rc_path, "w");
    CHECK(rc != NULL && fprintf(rc, "listen_port = not-a-port\n") > 0 &&
              fclose(rc) == 0,
          "cannot write invalid reload configuration");
    CHECK(kill(fixture.daemon, SIGHUP) == 0, "cannot send invalid SIGHUP");
    CHECK(control_status(&fixture, body, sizeof body) == 200,
          "invalid SIGHUP stopped the working control plane");
    CHECK(client_move(&clients[0], 0) == 0 &&
              service_until(clients, 2, false, false, true,
                            now_ms() + SIGNAL_TIMEOUT_MS) == 0,
          "invalid SIGHUP disconnected active clients");
    result = 0;

    for (int i = 0; i < 2; i++)
        client_disconnect(&clients[i]);
    fixture_cleanup(&fixture);
    return result;
}

static int test_sigusr1_emits_snapshot_without_stopping_service(void)
{
    static Fixture fixture;
    Client clients[2] = {0};
    char body[1024];
    int result = -1;

    CHECK(fixture_start(&fixture) == 0, "cannot start tetrisd and tetrislogd");
    CHECK(start_active_game(&fixture, clients) == 0,
          "cannot establish active game before SIGUSR1");
    CHECK(control_status(&fixture, body, sizeof body) == 200 &&
              strstr(body, "\"sessions\":2") != NULL &&
              strstr(body, "\"rooms\":1") != NULL,
          "control plane did not expose the expected pre-snapshot state");
    CHECK(kill(fixture.daemon, SIGUSR1) == 0, "cannot send SIGUSR1");
    CHECK(control_status(&fixture, body, sizeof body) == 200,
          "SIGUSR1 stopped the control plane");
    CHECK(wait_for_snapshot_log(&fixture, now_ms() + SIGNAL_TIMEOUT_MS) == 0,
          "SIGUSR1 did not emit a state snapshot to tetrislogd");
    CHECK(control_status(&fixture, body, sizeof body) == 200 &&
              strstr(body, "\"sessions\":2") != NULL &&
              strstr(body, "\"rooms\":1") != NULL,
          "SIGUSR1 changed the public snapshot");
    result = 0;

    for (int i = 0; i < 2; i++)
        client_disconnect(&clients[i]);
    fixture_cleanup(&fixture);
    return result;
}

static int test_broken_client_during_broadcast_keeps_server_alive(void)
{
    static Fixture fixture;
    Client clients[2] = {0};
    char body[1024];
    int result = -1;

    CHECK(fixture_start(&fixture) == 0, "cannot start tetrisd and tetrislogd");
    CHECK(start_active_game(&fixture, clients) == 0,
          "cannot establish active game before broken-client case");
    client_disconnect(&clients[1]);
    for (int i = 0; i < 64; i++)
        CHECK(client_move(&clients[0], i & 1) == 0,
              "remaining client could not send concurrent broadcast load");
    CHECK(service_until(clients, 1, false, false, true,
                        now_ms() + SIGNAL_TIMEOUT_MS) == 0,
          "remaining client stopped receiving state after peer disconnect");
    CHECK(control_status(&fixture, body, sizeof body) == 200,
          "broken client killed the daemon or its control plane");
    result = 0;

    client_disconnect(&clients[0]);
    fixture_cleanup(&fixture);
    return result;
}

static int test_hostile_handshakes_leave_valid_client_progressing(void)
{
    static Fixture fixture;
    Client valid = {0};
    int peers[3] = {-1, -1, -1};
    char body[1024];
    const uint8_t partial_length[] = {0, 0, 0, 0, 0, 0, 0, 32};
    const uint8_t too_large[] = {0, 0, 0, 0, 0, 1, 0, 0};
    long started = now_ms();
    int result = -1;

    CHECK(fixture_start(&fixture) == 0, "cannot start hostile-peer fixture");
    /* silent, fragmented valid-length nonce prefix, and invalid nonce length */
    CHECK((peers[0] = raw_connect(&fixture)) >= 0, "cannot open silent peer");
    CHECK((peers[1] = raw_connect(&fixture)) >= 0,
          "cannot open fragmented-handshake peer");
    CHECK(send_one_byte_at_a_time(peers[1], partial_length,
                                  sizeof partial_length - 1, 5) == 0,
          "cannot fragment nonce length field");
    CHECK((peers[2] = raw_connect(&fixture)) >= 0,
          "cannot open malformed-handshake peer");
    CHECK(send_one_byte_at_a_time(peers[2], too_large, sizeof too_large, 1) == 0,
          "cannot send oversized nonce length");
    close(peers[2]);
    peers[2] = -1; /* premature EOF after a malformed handshake */

    CHECK(connect_guest(&valid, &fixture, now_ms() + SIGNAL_TIMEOUT_MS) == 0,
          "slow or hostile handshakes starved a valid secure client");
    CHECK(client_join(&valid, 0) == 0 &&
              service_until(&valid, 1, false, true, false,
                            now_ms() + SIGNAL_TIMEOUT_MS) == 0 &&
              client_start(&valid) == 0 &&
              service_until(&valid, 1, false, false, true,
                            now_ms() + SIGNAL_TIMEOUT_MS) == 0,
          "valid client could not join and start beside hostile peers");
    CHECK(client_move(&valid, 0) == 0 && client_move(&valid, 1) == 0 &&
              service_until(&valid, 1, false, false, true,
                            now_ms() + SIGNAL_TIMEOUT_MS) == 0,
          "back-to-back encrypted commands lost STATE progress beside hostile peers");
    CHECK(control_status(&fixture, body, sizeof body) == 200,
          "hostile handshake peers stopped the control plane");
    result = 0;

    if (result != 0)
        test_output_failure_detailf(__FILE__, __LINE__,
                                    "phase=hostile-handshakes elapsed_ms=%ld "
                                    "silent_fd=%d fragmented_bytes=%zu",
                                    now_ms() - started, peers[0],
                                    sizeof partial_length - 1);
    client_disconnect(&valid);
    for (size_t i = 0; i < sizeof peers / sizeof peers[0]; i++)
        if (peers[i] >= 0)
            close(peers[i]);
    fixture_cleanup(&fixture);
    return result;
}

static int test_slow_reader_and_disconnect_do_not_stop_game(void)
{
    static Fixture fixture;
    Client clients[2] = {0};
    char body[1024];
    long started = now_ms();
    int result = -1;

    CHECK(fixture_start(&fixture) == 0, "cannot start slow-reader fixture");
    CHECK(start_active_game(&fixture, clients) == 0,
          "cannot establish active game beside slow reader");
    int receive_buffer = 512;
    CHECK(setsockopt(client_fd(&clients[1]), SOL_SOCKET, SO_RCVBUF,
                     &receive_buffer, sizeof receive_buffer) == 0,
          "cannot constrain slow reader receive buffer");

    /* Do not service clients[1].  Its receive window closes while client 0
     * continues to receive pushed STATE and send coalescible command bursts. */
    for (int i = 0; i < 80; i++)
    {
        CHECK(client_move(&clients[0], i & 1) == 0,
              "valid client could not send beside slow reader");
        CHECK(service_until(&clients[0], 1, false, false, true,
                            now_ms() + SIGNAL_TIMEOUT_MS) == 0,
              "valid client stopped receiving STATE beside slow reader");
    }
    client_disconnect(&clients[1]); /* EPIPE during later server broadcasts */
    CHECK(client_drop(&clients[0], 1) == 0 &&
              service_until(&clients[0], 1, false, false, true,
                            now_ms() + SIGNAL_TIMEOUT_MS) == 0,
          "abrupt slow-reader disconnect stopped valid game progress");
    CHECK(control_status(&fixture, body, sizeof body) == 200,
          "slow-reader disconnect killed tetrisd or its control plane");
    result = 0;

    if (result != 0)
        test_output_failure_detailf(__FILE__, __LINE__,
                                    "phase=slow-reader elapsed_ms=%ld "
                                    "valid_frames=%u slow_fd=%d",
                                    now_ms() - started, clients[0].frames_seen,
                                    client_fd(&clients[1]));
    for (int i = 0; i < 2; i++)
        client_disconnect(&clients[i]);
    fixture_cleanup(&fixture);
    return result;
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
    test_output_begin("test_tetrisd_signals");
    run("SIGHUP reload keeps active sessions and replaces listener",
        test_valid_reload_keeps_active_sessions);
    run("invalid SIGHUP retains the last working service",
        test_invalid_reload_preserves_old_service);
    run("SIGUSR1 emits a consistent state snapshot",
        test_sigusr1_emits_snapshot_without_stopping_service);
    run("broken client during broadcast does not kill tetrisd",
        test_broken_client_during_broadcast_keeps_server_alive);
    run("hostile fragmented handshakes do not starve valid encrypted traffic",
        test_hostile_handshakes_leave_valid_client_progressing);
    run("slow readers and abrupt disconnects do not stop game progress",
        test_slow_reader_and_disconnect_do_not_stop_game);
    test_output_summary(tests_run, tests_failed, 0);
    return tests_failed == 0 ? 0 : 1;
}
