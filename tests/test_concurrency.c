/* End-to-end load test for concurrent encrypted game clients. */

#include <fcntl.h>
#include <limits.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include "test_output.h"
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "tetrisu/client.h"

#define CLIENTS 50
#define ROOM_ID 42
#define SETTLE_MS 5000
#define LOAD_MS 2000

static long now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}

static void pause_ms(int ms)
{
    struct timespec ts = {.tv_sec = ms / 1000,
                          .tv_nsec = (long)(ms % 1000) * 1000000L};
    nanosleep(&ts, NULL);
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

static int wait_for_socket(const char *path, int timeout_ms)
{
    struct stat st;
    for (int waited = 0; waited < timeout_ms; waited += 20)
    {
        if (lstat(path, &st) == 0 && S_ISSOCK(st.st_mode))
            return 0;
        pause_ms(20);
    }
    return -1;
}

static int service_until(Client clients[], bool joined[], int games[],
                         int timeout_ms, bool need_games)
{
    long deadline = now_ms() + timeout_ms;
    while (now_ms() < deadline)
    {
        struct pollfd fds[CLIENTS];
        for (int i = 0; i < CLIENTS; i++)
        {
            fds[i].fd = client_fd(&clients[i]);
            fds[i].events = POLLIN;
            fds[i].revents = 0;
        }
        if (poll(fds, CLIENTS, 20) < 0)
            return -1;
        for (int i = 0; i < CLIENTS; i++)
        {
            if (!(fds[i].revents & (POLLIN | POLLHUP | POLLERR)))
                continue;
            ClientEvent ev = client_service(&clients[i]);
            if (ev == CLI_EV_DISCONNECT || ev == CLI_EV_REJECT)
                return -1;
            if (ev == CLI_EV_SESSION && clients[i].session.room_id == ROOM_ID)
                joined[i] = true;
            if (ev == CLI_EV_GAME)
                games[i]++;
        }

        bool done = true;
        for (int i = 0; i < CLIENTS; i++)
            if (!joined[i] || (need_games && games[i] == 0))
                done = false;
        if (done)
            return 0;
    }
    return -1;
}

int main(void)
{
    test_output_begin("test_concurrency");
    const char *stage = "setup";
    char repo[PATH_MAX], tmp[] = "/tmp/tetrish-concurrency-XXXXXX";
    if (getcwd(repo, sizeof repo) == NULL || mkdtemp(tmp) == NULL)
    {
        test_output_fail("concurrent encrypted-client load test setup");
        test_output_summary(1, 1, 0);
        return 1;
    }

    int port = reserve_port();
    char rc_path[PATH_MAX], ctl_path[PATH_MAX], bin_link[PATH_MAX];
    char auth_link[PATH_MAX], daemon_path[PATH_MAX], ca_path[PATH_MAX];
    snprintf(rc_path, sizeof rc_path, "%s/.tetrishrc", tmp);
    snprintf(ctl_path, sizeof ctl_path, "%s/tetrisd.ctl", tmp);
    snprintf(bin_link, sizeof bin_link, "%s/bin", tmp);
    snprintf(auth_link, sizeof auth_link, "%s/auth", tmp);
    snprintf(daemon_path, sizeof daemon_path, "%s/bin/tetrisd", repo);
    snprintf(ca_path, sizeof ca_path, "%s/auth/cacsertificate.crt", repo);

    char repo_bin[PATH_MAX], repo_auth[PATH_MAX];
    snprintf(repo_bin, sizeof repo_bin, "%s/bin", repo);
    snprintf(repo_auth, sizeof repo_auth, "%s/auth", repo);
    FILE *rc = fopen(rc_path, "w");
    if (port < 0 || rc == NULL || symlink(repo_bin, bin_link) != 0 ||
        symlink(repo_auth, auth_link) != 0)
        goto fail_setup;
    fprintf(rc,
            "listen_port = %d\nctl_ipc = %s\nlog_ipc = %s/no-log.sock\n"
            "cert_path = auth/server_signed.crt\n"
            "key_path = auth/private_key.pem\n",
            port, ctl_path, tmp);
    fclose(rc);
    rc = NULL;

    pid_t daemon = fork();
    if (daemon == 0)
    {
        if (getenv("TETRISH_TEST_VERBOSE") == NULL)
        {
            int nullfd = open("/dev/null", O_RDWR);
            if (nullfd >= 0)
            {
                dup2(nullfd, STDOUT_FILENO);
                dup2(nullfd, STDERR_FILENO);
            }
        }
        setenv("TETRISH_ROOT", tmp, 1);
        execl(daemon_path, "tetrisd", (char *)NULL);
        _exit(127);
    }
    if (daemon < 0 || wait_for_socket(ctl_path, 3000) != 0)
        goto fail_daemon;

    stage = "connect/join";
    static Client clients[CLIENTS];
    bool joined[CLIENTS] = {false};
    int games[CLIENTS] = {0};
    int connected = 0;
    for (; connected < CLIENTS; connected++)
    {
        if (client_connect(&clients[connected], "127.0.0.1", port, ca_path) !=
                0 ||
            client_guest(&clients[connected]) != 0 ||
            client_join(&clients[connected], ROOM_ID) != 0)
            goto fail_clients;
    }
    stage = "join acknowledgements";
    if (service_until(clients, joined, games, SETTLE_MS, false) != 0)
        goto fail_clients;
    stage = "start";
    if (client_start(&clients[0]) != 0)
        goto fail_clients;

    stage = "command load";
    long load_end = now_ms() + LOAD_MS;
    int commands = 0;
    while (now_ms() < load_end)
    {
        for (int i = 0; i < CLIENTS; i++)
        {
            if (client_move(&clients[i], commands & 1) != 0)
                goto fail_clients;
            commands++;
        }
        if (service_until(clients, joined, games, 20, false) != 0)
            goto fail_clients;
    }
    stage = "state broadcast";
    if (service_until(clients, joined, games, SETTLE_MS, true) != 0)
        goto fail_clients;

    for (int i = 0; i < CLIENTS; i++)
        client_disconnect(&clients[i]);
    kill(daemon, SIGTERM);
    int status;
    waitpid(daemon, &status, 0);
    unlink(ctl_path);
    unlink(rc_path);
    unlink(bin_link);
    unlink(auth_link);
    rmdir(tmp);
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
    {
        test_output_fail("tetrisd shuts down cleanly");
        test_output_summary(1, 1, 0);
        return 1;
    }
    test_output_pass("encrypted clients receive game state under load");
    test_output_summary(1, 0, 0);
    return 0;

fail_clients:
    test_output_failure_detailf(__FILE__, __LINE__,
                                "concurrency stage failed: %s", stage);
    for (int i = 0; i < connected; i++)
        test_output_failure_detailf(
            __FILE__, __LINE__, "client %d joined=%d games=%d fd=%d", i,
            joined[i], games[i], client_fd(&clients[i]));
    for (int i = 0; i < connected; i++)
        client_disconnect(&clients[i]);
fail_daemon:
    if (daemon > 0)
    {
        kill(daemon, SIGTERM);
        waitpid(daemon, NULL, 0);
    }
fail_setup:
    if (rc != NULL)
        fclose(rc);
    unlink(ctl_path);
    unlink(rc_path);
    unlink(bin_link);
    unlink(auth_link);
    rmdir(tmp);
    test_output_fail("concurrent encrypted-client load test");
    test_output_summary(1, 1, 0);
    return 1;
}
