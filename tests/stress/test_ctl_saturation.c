/* End-to-end shutdown race matrix for the local control plane. */

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <netinet/in.h>
#include <poll.h>
#include <semaphore.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "test_output.h"
#include "tetrisu/client.h"

#define FLOOD_CONNECTIONS 64
#define PHASE_DEADLINE_MS 8000
#define CONTROL_TIMEOUT_MS 3000
#define DAEMON_TIMEOUT_MS 5000

typedef enum
{
    PHASE_ACCEPT,
    PHASE_HANDSHAKE,
    PHASE_AUTHENTICATION,
    PHASE_ROOM_JOIN,
    PHASE_ACTIVE_COMMANDS,
    PHASE_CLIENT_DISCONNECT,
    PHASE_LOGGER_SATURATION,
    PHASE_DATABASE_ACTIVITY,
} ShutdownPhase;

typedef struct
{
    char tmp[PATH_MAX];
    char rc_path[PATH_MAX];
    char ctl_path[PATH_MAX];
    char log_path[PATH_MAX];
    char db_path[PATH_MAX];
    char bin_link[PATH_MAX];
    char auth_link[PATH_MAX];
    char daemon_path[PATH_MAX];
    char ctl_bin[PATH_MAX];
    char ca_path[PATH_MAX];
    pid_t daemon;
    int port;
    int logger_fd;
    int db_fd;
    int db_peer;
    bool owns_register_semaphore;
    int flood[FLOOD_CONNECTIONS];
    int flood_count;
} TestEnv;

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

static const char *phase_name(ShutdownPhase phase)
{
    switch (phase)
    {
    case PHASE_ACCEPT:
        return "accept";
    case PHASE_HANDSHAKE:
        return "handshake";
    case PHASE_AUTHENTICATION:
        return "authentication";
    case PHASE_ROOM_JOIN:
        return "room join";
    case PHASE_ACTIVE_COMMANDS:
        return "active command load";
    case PHASE_CLIENT_DISCONNECT:
        return "client disconnect";
    case PHASE_LOGGER_SATURATION:
        return "logger saturation";
    case PHASE_DATABASE_ACTIVITY:
        return "database activity";
    }
    return "unknown";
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

static int wait_for_socket(const char *path, long deadline_ms)
{
    struct stat st;
    while (now_ms() < deadline_ms)
    {
        if (lstat(path, &st) == 0 && S_ISSOCK(st.st_mode))
            return 0;
        pause_ms(10);
    }
    return -1;
}

static int wait_for_exit(pid_t pid, long deadline_ms, int *status)
{
    while (now_ms() < deadline_ms)
    {
        pid_t rc = waitpid(pid, status, WNOHANG);
        if (rc == pid)
            return 0;
        if (rc < 0)
            return -1;
        pause_ms(10);
    }
    return -1;
}

static int unix_listener(const char *path, int type)
{
    int fd = socket(AF_UNIX, type, 0);
    if (fd < 0)
        return -1;
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof addr);
    addr.sun_family = AF_UNIX;
    if (strlen(path) >= sizeof addr.sun_path)
    {
        close(fd);
        return -1;
    }
    snprintf(addr.sun_path, sizeof addr.sun_path, "%s", path);
    if (bind(fd, (struct sockaddr *)&addr, sizeof addr) != 0 ||
        (type == SOCK_STREAM && listen(fd, 8) != 0))
    {
        close(fd);
        return -1;
    }
    return fd;
}

static void cleanup_env(TestEnv *env)
{
    for (int i = 0; i < env->flood_count; i++)
        close(env->flood[i]);
    env->flood_count = 0;
    if (env->logger_fd >= 0)
        close(env->logger_fd);
    if (env->db_fd >= 0)
        close(env->db_fd);
    if (env->db_peer >= 0)
        close(env->db_peer);
    unlink(env->ctl_path);
    unlink(env->log_path);
    unlink(env->db_path);
    if (env->owns_register_semaphore)
        (void)sem_unlink("/tetrish_register");
    unlink(env->rc_path);
    unlink(env->bin_link);
    unlink(env->auth_link);
    rmdir(env->tmp);
}

static void kill_daemon(TestEnv *env)
{
    if (env->daemon > 0)
    {
        (void)kill(env->daemon, SIGTERM);
        while (waitpid(env->daemon, NULL, 0) < 0 && errno == EINTR)
            ;
        env->daemon = -1;
    }
}

static int start_env(TestEnv *env, ShutdownPhase phase, long deadline_ms)
{
    char root[PATH_MAX], root_bin[PATH_MAX], root_auth[PATH_MAX];
    memset(env, 0, sizeof *env);
    env->daemon = -1;
    env->logger_fd = -1;
    env->db_fd = -1;
    env->db_peer = -1;
    env->port = reserve_port();
    snprintf(env->tmp, sizeof env->tmp, "/tmp/tetrish-ctl-race-XXXXXX");
    if (env->port < 0 || getcwd(root, sizeof root) == NULL ||
        mkdtemp(env->tmp) == NULL)
        return -1;

    snprintf(env->rc_path, sizeof env->rc_path, "%s/.tetrishrc", env->tmp);
    snprintf(env->ctl_path, sizeof env->ctl_path, "%s/tetrisd.ctl", env->tmp);
    snprintf(env->log_path, sizeof env->log_path, "%s/tetrislogd.sock", env->tmp);
    snprintf(env->db_path, sizeof env->db_path, "%s/tetrisdb.sock", env->tmp);
    snprintf(env->bin_link, sizeof env->bin_link, "%s/bin", env->tmp);
    snprintf(env->auth_link, sizeof env->auth_link, "%s/auth", env->tmp);
    snprintf(env->daemon_path, sizeof env->daemon_path, "%s/bin/tetrisd", root);
    snprintf(env->ctl_bin, sizeof env->ctl_bin, "%s/bin/tetrisctl", root);
    snprintf(env->ca_path, sizeof env->ca_path, "%s/auth/cacsertificate.crt", root);
    snprintf(root_bin, sizeof root_bin, "%s/bin", root);
    snprintf(root_auth, sizeof root_auth, "%s/auth", root);

    if (phase == PHASE_LOGGER_SATURATION)
    {
        env->logger_fd = unix_listener(env->log_path, SOCK_DGRAM);
        int bytes = 256;
        if (env->logger_fd < 0 ||
            setsockopt(env->logger_fd, SOL_SOCKET, SO_RCVBUF, &bytes,
                       sizeof bytes) != 0)
            goto fail;
    }
    if (phase == PHASE_DATABASE_ACTIVITY)
    {
        (void)sem_unlink("/tetrish_register");
        env->owns_register_semaphore = true;
        env->db_fd = unix_listener(env->db_path, SOCK_STREAM);
        if (env->db_fd < 0)
            goto fail;
    }

    FILE *rc = fopen(env->rc_path, "w");
    if (rc == NULL || symlink(root_bin, env->bin_link) != 0 ||
        symlink(root_auth, env->auth_link) != 0)
    {
        if (rc != NULL)
            fclose(rc);
        goto fail;
    }
    fprintf(rc,
            "listen_port = %d\nctl_ipc = %s\nlog_ipc = %s\n"
            "db_ipc = %s\nauth_pbkdf2_iters = 1\n"
            "cert_path = auth/server_signed.crt\n"
            "key_path = auth/private_key.pem\n",
            env->port, env->ctl_path, env->log_path, env->db_path);
    fclose(rc);

    env->daemon = fork();
    if (env->daemon == 0)
    {
        if (getenv("TETRISH_TEST_VERBOSE") == NULL)
        {
            int nullfd = open("/dev/null", O_RDWR);
            if (nullfd >= 0)
            {
                dup2(nullfd, STDOUT_FILENO);
                dup2(nullfd, STDERR_FILENO);
                close(nullfd);
            }
        }
        setenv("TETRISH_ROOT", env->tmp, 1);
        execl(env->daemon_path, "tetrisd", (char *)NULL);
        _exit(127);
    }
    if (env->daemon < 0 || wait_for_socket(env->ctl_path, deadline_ms) != 0)
        goto fail;
    return 0;

fail:
    kill_daemon(env);
    cleanup_env(env);
    return -1;
}

static int flood_listener(TestEnv *env, bool send_partial_handshake)
{
    struct sockaddr_in addr = {.sin_family = AF_INET,
                               .sin_addr.s_addr = htonl(INADDR_LOOPBACK),
                               .sin_port = htons((unsigned short)env->port)};
    for (int i = 0; i < FLOOD_CONNECTIONS; i++)
    {
        int fd = socket(AF_INET, SOCK_STREAM, 0);
        if (fd < 0)
            break;
        int flags = fcntl(fd, F_GETFL, 0);
        if (flags >= 0)
            (void)fcntl(fd, F_SETFL, flags | O_NONBLOCK);
        if (connect(fd, (struct sockaddr *)&addr, sizeof addr) != 0 &&
            errno != EINPROGRESS)
        {
            close(fd);
            continue;
        }
        if (send_partial_handshake)
            (void)write(fd, "x", 1);
        env->flood[env->flood_count++] = fd;
    }
    return env->flood_count >= 16 ? 0 : -1;
}

static int service_until(Client clients[], int count, bool want_auth,
                         bool want_join, bool want_game, long deadline_ms)
{
    bool auth[2] = {false};
    bool joined[2] = {false};
    bool game[2] = {false};
    while (now_ms() < deadline_ms)
    {
        struct pollfd fds[2];
        for (int i = 0; i < count; i++)
        {
            fds[i].fd = client_fd(&clients[i]);
            fds[i].events = POLLIN;
            fds[i].revents = 0;
        }
        if (poll(fds, (nfds_t)count, 10) < 0)
            return -1;
        bool done = true;
        for (int i = 0; i < count; i++)
        {
            if (!(fds[i].revents & (POLLIN | POLLHUP | POLLERR)))
            {
                if ((want_auth && !auth[i]) || (want_join && !joined[i]) ||
                    (want_game && !game[i]))
                    done = false;
                continue;
            }
            ClientEvent event = client_service(&clients[i]);
            if (event == CLI_EV_DISCONNECT || event == CLI_EV_REJECT)
                return -1;
            auth[i] = auth[i] || event == CLI_EV_AUTH_OK;
            joined[i] = joined[i] ||
                        (event == CLI_EV_SESSION && clients[i].have_session);
            game[i] = game[i] || event == CLI_EV_GAME;
            if ((want_auth && !auth[i]) || (want_join && !joined[i]) ||
                (want_game && !game[i]))
                done = false;
        }
        if (done)
            return 0;
        pause_ms(5);
    }
    return -1;
}

static int connect_guest(Client *client, const TestEnv *env, long deadline_ms)
{
    if (client_connect(client, "127.0.0.1", env->port, env->ca_path) != 0 ||
        client_guest(client) != 0)
        return -1;
    return service_until(client, 1, true, false, false, deadline_ms);
}

static int prepare_phase(TestEnv *env, ShutdownPhase phase, long deadline_ms,
                         Client clients[], int *client_count)
{
    if (flood_listener(env, phase == PHASE_HANDSHAKE) != 0)
        return -1;
    if (phase == PHASE_ACCEPT || phase == PHASE_HANDSHAKE ||
        phase == PHASE_LOGGER_SATURATION)
        return 0;

    if (connect_guest(&clients[0], env, deadline_ms) != 0)
        return -1;
    *client_count = 1;
    if (phase == PHASE_AUTHENTICATION)
        return 0;

    if (phase == PHASE_DATABASE_ACTIVITY)
    {
        Client db_client;
        if (client_connect(&db_client, "127.0.0.1", env->port, env->ca_path) !=
                0 ||
            client_register(&db_client, "shutdown86", "test-password") != 0)
            return -1;
        /* The fake SocketRunner accepts a connection but never greets it. */
        int flags = fcntl(env->db_fd, F_GETFL, 0);
        if (flags < 0 || fcntl(env->db_fd, F_SETFL, flags | O_NONBLOCK) != 0)
        {
            client_disconnect(&db_client);
            return -1;
        }
        while (now_ms() < deadline_ms)
        {
            env->db_peer = accept(env->db_fd, NULL, NULL);
            if (env->db_peer >= 0)
                break;
            if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)
            {
                client_disconnect(&db_client);
                return -1;
            }
            pause_ms(5);
        }
        client_disconnect(&db_client);
        return env->db_peer >= 0 ? 0 : -1;
    }

    if (client_join(&clients[0], 86) != 0 ||
        service_until(clients, 1, false, true, false, deadline_ms) != 0)
        return -1;
    if (phase == PHASE_ROOM_JOIN)
        return 0;
    if (phase == PHASE_CLIENT_DISCONNECT)
    {
        client_disconnect(&clients[0]);
        *client_count = 0;
        return 0;
    }

    if (connect_guest(&clients[1], env, deadline_ms) != 0 ||
        client_join(&clients[1], 86) != 0 ||
        service_until(&clients[1], 1, false, true, false, deadline_ms) != 0 ||
        client_start(&clients[0]) != 0 ||
        service_until(clients, 2, false, false, true, deadline_ms) != 0)
        return -1;
    *client_count = 2;
    for (int i = 0; i < 32; i++)
        if (client_move(&clients[i % 2], i & 1) != 0)
            return -1;
    return 0;
}

static int run_control(const TestEnv *env, const char *command,
                       long deadline_ms)
{
    pid_t ctl = fork();
    if (ctl == 0)
    {
        execl(env->ctl_bin, "tetrisctl", "--socket", env->ctl_path, command,
              (char *)NULL);
        _exit(127);
    }
    int status = 0;
    if (ctl <= 0 || wait_for_exit(ctl, deadline_ms, &status) != 0)
    {
        if (ctl > 0)
        {
            (void)kill(ctl, SIGTERM);
            while (waitpid(ctl, NULL, 0) < 0 && errno == EINTR)
                ;
        }
        return -1;
    }
    return WIFEXITED(status) && WEXITSTATUS(status) == 0 ? 0 : -1;
}

static int run_case(ShutdownPhase phase)
{
    TestEnv env;
    Client clients[2];
    int client_count = 0;
    long started = now_ms();
    long deadline = started + PHASE_DEADLINE_MS;
    int result = -1;

    memset(clients, 0, sizeof clients);
    if (start_env(&env, phase, deadline) != 0 ||
        prepare_phase(&env, phase, deadline, clients, &client_count) != 0 ||
        run_control(&env, "status", deadline < now_ms() + CONTROL_TIMEOUT_MS
                                         ? deadline
                                         : now_ms() + CONTROL_TIMEOUT_MS) != 0 ||
        run_control(&env, "shutdown", deadline < now_ms() + CONTROL_TIMEOUT_MS
                                           ? deadline
                                           : now_ms() + CONTROL_TIMEOUT_MS) != 0)
        goto done;

    int status = 0;
    if (wait_for_exit(env.daemon,
                      deadline < now_ms() + DAEMON_TIMEOUT_MS
                          ? deadline
                          : now_ms() + DAEMON_TIMEOUT_MS,
                      &status) != 0 ||
        !WIFEXITED(status) || WEXITSTATUS(status) != 0)
        goto done;
    env.daemon = -1;
    struct stat st;
    if (lstat(env.ctl_path, &st) == 0 || errno != ENOENT)
        goto done;
    result = 0;

done:
    for (int i = 0; i < client_count; i++)
        client_disconnect(&clients[i]);
    if (result != 0)
        test_output_failure_detailf(__FILE__, __LINE__,
                                    "phase=%s elapsed_ms=%ld deadline_ms=%d",
                                    phase_name(phase), now_ms() - started,
                                    PHASE_DEADLINE_MS);
    kill_daemon(&env);
    cleanup_env(&env);
    return result;
}

int main(void)
{
    static const ShutdownPhase phases[] = {
        PHASE_ACCEPT, PHASE_HANDSHAKE, PHASE_AUTHENTICATION, PHASE_ROOM_JOIN,
        PHASE_ACTIVE_COMMANDS, PHASE_CLIENT_DISCONNECT, PHASE_LOGGER_SATURATION,
        PHASE_DATABASE_ACTIVITY,
    };
    int failed = 0;

    test_output_begin("test_ctl_saturation");
    for (size_t i = 0; i < sizeof phases / sizeof phases[0]; i++)
    {
        char name[96];
        snprintf(name, sizeof name, "control shutdown under flooded TCP: %s",
                 phase_name(phases[i]));
        if (run_case(phases[i]) == 0)
            test_output_pass(name);
        else
        {
            test_output_fail(name);
            failed++;
        }
    }
    test_output_summary((int)(sizeof phases / sizeof phases[0]), failed, 0);
    return failed == 0 ? 0 : 1;
}
