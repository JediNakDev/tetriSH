/* End-to-end load tests for concurrent encrypted game clients. */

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

#include "libtetrisutil/limits.h"
#include "test_output.h"
#include "tetrisu/client.h"

#define DEFAULT_SETTLE_MS 5000
#define DEFAULT_LOAD_MS 2000
#define DEFAULT_COMMAND_INTERVAL_MS 100
#define DEFAULT_ONE_ROOM_ID 42

static const int distributed_room_sizes[] = {
    9, 21, 4, 16, 13, 1, 27, 7, 18, 11, 4, 23, 10, 14, 1, 20, 8, 17, 6, 24,
};

typedef enum
{
    ONE_ROOM,
    ONE_PLAYER_PER_ROOM,
    DISTRIBUTED_ROOMS,
} ScenarioLayout;

typedef struct
{
    const char *name;
    ScenarioLayout layout;
} Scenario;

typedef struct
{
    char tmp[PATH_MAX];
    char rc_path[PATH_MAX];
    char ctl_path[PATH_MAX];
    char bin_link[PATH_MAX];
    char auth_link[PATH_MAX];
    char daemon_path[PATH_MAX];
    char ca_path[PATH_MAX];
    pid_t daemon;
} TestEnv;

typedef struct
{
    int settle_ms;
    int load_ms;
    int command_interval_ms;
    int one_room_id;
} TestConfig;

static TestConfig config = {
    .settle_ms = DEFAULT_SETTLE_MS,
    .load_ms = DEFAULT_LOAD_MS,
    .command_interval_ms = DEFAULT_COMMAND_INTERVAL_MS,
    .one_room_id = DEFAULT_ONE_ROOM_ID,
};

static int read_config_int(const char *name, int current, int min, int max,
                           int *result)
{
    const char *value = getenv(name);
    if (value == NULL)
    {
        *result = current;
        return 0;
    }

    char *end;
    errno = 0;
    long parsed = strtol(value, &end, 10);
    if (errno != 0 || end == value || *end != '\0' || parsed < min ||
        parsed > max)
    {
        fprintf(stderr, "%s must be an integer from %d to %d\n", name, min,
                max);
        return -1;
    }
    *result = (int)parsed;
    return 0;
}

static int read_config(void)
{
    return read_config_int("SETTLE_MS", config.settle_ms, 1, INT_MAX,
                           &config.settle_ms) == 0 &&
                   read_config_int("LOAD_MS", config.load_ms, 1, INT_MAX,
                                   &config.load_ms) == 0 &&
                   read_config_int("COMMAND_INTERVAL_MS",
                                   config.command_interval_ms, 1, INT_MAX,
                                   &config.command_interval_ms) == 0 &&
                   read_config_int("ONE_ROOM_ID", config.one_room_id, 1,
                                   UINT8_MAX, &config.one_room_id) == 0
               ? 0
               : -1;
}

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

static int expected_room(ScenarioLayout layout, int client)
{
    if (layout == ONE_ROOM)
        return config.one_room_id;
    if (layout == ONE_PLAYER_PER_ROOM)
        return client + 1;

    int first = 0;
    int rooms =
        (int)(sizeof distributed_room_sizes / sizeof distributed_room_sizes[0]);
    for (int room = 0; room < rooms; room++)
    {
        first += distributed_room_sizes[room];
        if (client < first)
            return room + 1;
    }
    return -1;
}

static int service_once(Client clients[], bool joined[], int games[],
                        ScenarioLayout layout, int timeout_ms)
{
    struct pollfd fds[MAX_SESSIONS];
    for (int i = 0; i < MAX_SESSIONS; i++)
    {
        fds[i].fd = client_fd(&clients[i]);
        fds[i].events = POLLIN;
        fds[i].revents = 0;
    }
    if (poll(fds, MAX_SESSIONS, timeout_ms) < 0)
        return -1;
    for (int i = 0; i < MAX_SESSIONS; i++)
    {
        if (!(fds[i].revents & (POLLIN | POLLHUP | POLLERR)))
            continue;
        ClientEvent ev = client_service(&clients[i]);
        if (ev == CLI_EV_DISCONNECT || ev == CLI_EV_REJECT)
            return -1;
        if (ev == CLI_EV_SESSION &&
            clients[i].session.room_id == expected_room(layout, i))
            joined[i] = true;
        if (ev == CLI_EV_GAME)
            games[i]++;
    }
    return 0;
}

static int service_until(Client clients[], bool joined[], int games[],
                         ScenarioLayout layout, int timeout_ms, bool need_games)
{
    long deadline = now_ms() + timeout_ms;
    while (now_ms() < deadline)
    {
        if (service_once(clients, joined, games, layout, 20) != 0)
            return -1;

        bool done = true;
        for (int i = 0; i < MAX_SESSIONS; i++)
            if (!joined[i] || (need_games && games[i] == 0))
                done = false;
        if (done)
            return 0;
    }
    return -1;
}

static void stop_daemon(TestEnv *env)
{
    if (env->daemon > 0)
    {
        kill(env->daemon, SIGTERM);
        waitpid(env->daemon, NULL, 0);
        env->daemon = -1;
    }
}

static void clean_env(TestEnv *env)
{
    unlink(env->ctl_path);
    unlink(env->rc_path);
    unlink(env->bin_link);
    unlink(env->auth_link);
    rmdir(env->tmp);
}

static int start_daemon(TestEnv *env)
{
    char repo[PATH_MAX];
    char repo_bin[PATH_MAX], repo_auth[PATH_MAX];
    int port = reserve_port();

    memset(env, 0, sizeof *env);
    env->daemon = -1;
    snprintf(env->tmp, sizeof env->tmp, "/tmp/tetrish-load-XXXXXX");
    if (port < 0 || getcwd(repo, sizeof repo) == NULL ||
        mkdtemp(env->tmp) == NULL)
        return -1;

    snprintf(env->rc_path, sizeof env->rc_path, "%s/.tetrishrc", env->tmp);
    snprintf(env->ctl_path, sizeof env->ctl_path, "%s/tetrisd.ctl", env->tmp);
    snprintf(env->bin_link, sizeof env->bin_link, "%s/bin", env->tmp);
    snprintf(env->auth_link, sizeof env->auth_link, "%s/auth", env->tmp);
    snprintf(env->daemon_path, sizeof env->daemon_path, "%s/bin/tetrisd", repo);
    snprintf(env->ca_path, sizeof env->ca_path, "%s/auth/cacsertificate.crt",
             repo);
    snprintf(repo_bin, sizeof repo_bin, "%s/bin", repo);
    snprintf(repo_auth, sizeof repo_auth, "%s/auth", repo);

    FILE *rc = fopen(env->rc_path, "w");
    if (rc == NULL || symlink(repo_bin, env->bin_link) != 0 ||
        symlink(repo_auth, env->auth_link) != 0)
    {
        if (rc != NULL)
            fclose(rc);
        clean_env(env);
        return -1;
    }
    fprintf(rc,
            "listen_port = %d\nctl_ipc = %s\nlog_ipc = %s/no-log.sock\n"
            "cert_path = auth/server_signed.crt\n"
            "key_path = auth/private_key.pem\n",
            port, env->ctl_path, env->tmp);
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
            }
        }
        setenv("TETRISH_ROOT", env->tmp, 1);
        execl(env->daemon_path, "tetrisd", (char *)NULL);
        _exit(127);
    }
    if (env->daemon < 0 || wait_for_socket(env->ctl_path, 3000) != 0)
    {
        stop_daemon(env);
        clean_env(env);
        return -1;
    }
    return port;
}

static int start_rooms(Client clients[], ScenarioLayout layout)
{
    bool started[UINT8_MAX + 1] = {false};
    for (int i = 0; i < MAX_SESSIONS; i++)
    {
        int room = expected_room(layout, i);
        if (!started[room])
        {
            if (client_start(&clients[i]) != 0)
                return -1;
            started[room] = true;
        }
    }
    return 0;
}

static int apply_command_load(Client clients[], bool joined[], int games[],
                              ScenarioLayout layout)
{
    long load_end = now_ms() + config.load_ms;
    long next_commands = now_ms();
    int command = 0;

    while (now_ms() < load_end)
    {
        long now = now_ms();
        if (now >= next_commands)
        {
            for (int i = 0; i < MAX_SESSIONS; i++)
                if (client_move(&clients[i], command & 1) != 0)
                    return -1;
            command++;

            /* Average clickers reach 5-7 clicks per second. A 100 ms
             * interval deliberately tests a faster 10 clicks per second. */
            next_commands = now + config.command_interval_ms;
        }

        long wait_until = next_commands < load_end ? next_commands : load_end;
        int timeout_ms = (int)(wait_until - now_ms());
        if (timeout_ms < 0)
            timeout_ms = 0;
        if (service_once(clients, joined, games, layout, timeout_ms) != 0)
            return -1;
    }
    return 0;
}

static int silence_stdout(void)
{
    fflush(stdout);
    int saved_stdout = dup(STDOUT_FILENO);
    int nullfd = open("/dev/null", O_WRONLY);
    if (saved_stdout < 0 || nullfd < 0 ||
        dup2(nullfd, STDOUT_FILENO) < 0)
    {
        if (saved_stdout >= 0)
            close(saved_stdout);
        if (nullfd >= 0)
            close(nullfd);
        return -1;
    }
    close(nullfd);
    return saved_stdout;
}

static int restore_stdout(int saved_stdout)
{
    if (saved_stdout < 0)
        return 0;
    fflush(stdout);
    int result = dup2(saved_stdout, STDOUT_FILENO);
    close(saved_stdout);
    return result < 0 ? -1 : 0;
}

static int run_scenario(const Scenario *scenario)
{
    TestEnv env;
    static Client clients[MAX_SESSIONS];
    bool joined[MAX_SESSIONS] = {false};
    int games[MAX_SESSIONS] = {0};
    const char *stage = "setup";
    int connected = 0;
    int saved_stdout = -1;
    int port = start_daemon(&env);
    if (port < 0)
        goto fail;

    stage = "connect/join";
    if (getenv("TETRISH_TEST_VERBOSE") == NULL &&
        (saved_stdout = silence_stdout()) < 0)
        goto fail_clients;
    for (; connected < MAX_SESSIONS; connected++)
    {
        int room = expected_room(scenario->layout, connected);
        if (room < 1 || room > UINT8_MAX ||
            client_connect(&clients[connected], "127.0.0.1", port,
                           env.ca_path) != 0 ||
            client_guest(&clients[connected]) != 0 ||
            client_join(&clients[connected], (uint8_t)room) != 0)
            goto fail_clients;
    }
    int restore_result = restore_stdout(saved_stdout);
    saved_stdout = -1;
    if (restore_result != 0)
        goto fail_clients;

    stage = "join acknowledgements";
    if (service_until(clients, joined, games, scenario->layout,
                      config.settle_ms,
                      false) != 0)
        goto fail_clients;
    stage = "start rooms";
    if (start_rooms(clients, scenario->layout) != 0)
        goto fail_clients;
    stage = "initial game state";
    if (service_until(clients, joined, games, scenario->layout,
                      config.settle_ms,
                      true) != 0)
        goto fail_clients;

    memset(games, 0, sizeof games);
    stage = "command load";
    if (apply_command_load(clients, joined, games, scenario->layout) != 0)
        goto fail_clients;
    stage = "state broadcast";
    if (service_until(clients, joined, games, scenario->layout,
                      config.settle_ms,
                      true) != 0)
        goto fail_clients;

    for (int i = 0; i < MAX_SESSIONS; i++)
        client_disconnect(&clients[i]);
    stop_daemon(&env);
    clean_env(&env);
    return 0;

fail_clients:
    restore_stdout(saved_stdout);
    for (int i = 0; i < connected; i++)
        client_disconnect(&clients[i]);
    stop_daemon(&env);
    clean_env(&env);
fail:
    test_output_failure_detailf(__FILE__, __LINE__, "%s stage failed: %s",
                                scenario->name, stage);
    return -1;
}

int main(void)
{
    static const Scenario scenarios[] = {
        {"254 players in one room", ONE_ROOM},
        {"254 rooms with one player each", ONE_PLAYER_PER_ROOM},
        {"254 players distributed across 20 rooms", DISTRIBUTED_ROOMS},
    };
    int failed = 0;

    test_output_begin("test_load");
    if (read_config() != 0)
    {
        test_output_fail("valid runtime configuration");
        test_output_summary(1, 1, 0);
        return 1;
    }
    printf("SETTLE_MS=%d LOAD_MS=%d COMMAND_INTERVAL_MS=%d ONE_ROOM_ID=%d\n",
           config.settle_ms, config.load_ms, config.command_interval_ms,
           config.one_room_id);
    for (size_t i = 0; i < sizeof scenarios / sizeof scenarios[0]; i++)
    {
        if (run_scenario(&scenarios[i]) == 0)
            test_output_pass(scenarios[i].name);
        else
        {
            test_output_fail(scenarios[i].name);
            failed++;
        }
    }
    test_output_summary(3, failed, 0);
    return failed == 0 ? 0 : 1;
}
