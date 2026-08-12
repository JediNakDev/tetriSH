/* Production-boundary playable journey through tetrisu in a real PTY. */

#define _DARWIN_C_SOURCE

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "test_output.h"

#define START_TIMEOUT_MS 3000
#define SCREEN_TIMEOUT_MS 5000
#define GAMEOVER_TIMEOUT_MS 8000
#define OUTPUT_CAP 262144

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
    char tetrisu[PATH_MAX];
    int port;
    pid_t daemon;
    pid_t logger;
    pid_t client;
    int pty_master;
} Fixture;

typedef struct
{
    char data[OUTPUT_CAP];
    size_t used;
    const char *phase;
    bool saw_game_screen;
    bool saw_state_render;
    bool saw_game_over;
    bool saw_line_update;
    int client_status;
} Journey;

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

static int write_config(const Fixture *fixture)
{
    FILE *rc = fopen(fixture->rc_path, "w");
    if (rc == NULL)
        return -1;
    int written = fprintf(
        rc,
        "listen_port = %d\nctl_ipc = %s\nlog_ipc = %s\nlog_path = %s\n"
        "log_level = debug\nlog_db = off\nauth_pbkdf2_iters = 1\n"
        "cert_path = auth/server_signed.crt\nkey_path = auth/private_key.pem\n"
        "ca_path = auth/cacsertificate.crt\n",
        fixture->port, fixture->ctl_path, fixture->log_socket, fixture->log_path);
    return written < 0 || fclose(rc) != 0 ? -1 : 0;
}

static void stop_child(pid_t *pid)
{
    if (*pid <= 0)
        return;
    (void)kill(*pid, SIGTERM);
    long deadline = now_ms() + START_TIMEOUT_MS;
    while (now_ms() < deadline)
    {
        pid_t rc = waitpid(*pid, NULL, WNOHANG);
        if (rc == *pid || (rc < 0 && errno == ECHILD))
        {
            *pid = -1;
            return;
        }
        pause_ms(10);
    }
    (void)kill(*pid, SIGKILL);
    while (waitpid(*pid, NULL, 0) < 0 && errno == EINTR)
        ;
    *pid = -1;
}

static void fixture_cleanup(Fixture *fixture)
{
    stop_child(&fixture->client);
    stop_child(&fixture->daemon);
    stop_child(&fixture->logger);
    if (fixture->pty_master >= 0)
        close(fixture->pty_master);
    unlink(fixture->ctl_path);
    unlink(fixture->log_socket);
    unlink(fixture->log_path);
    unlink(fixture->rc_path);
    unlink(fixture->bin_link);
    unlink(fixture->auth_link);
    rmdir(fixture->dir);
}

static int fixture_start(Fixture *fixture)
{
    char root[PATH_MAX], root_bin[PATH_MAX], root_auth[PATH_MAX];
    memset(fixture, 0, sizeof *fixture);
    fixture->daemon = -1;
    fixture->logger = -1;
    fixture->client = -1;
    fixture->pty_master = -1;
    fixture->port = reserve_port();
    snprintf(fixture->dir, sizeof fixture->dir, "/tmp/tetrish-playable-XXXXXX");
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
    snprintf(fixture->tetrisu, sizeof fixture->tetrisu, "%s/bin/tetrisu", root);
    snprintf(root_bin, sizeof root_bin, "%s/bin", root);
    snprintf(root_auth, sizeof root_auth, "%s/auth", root);
    if (symlink(root_bin, fixture->bin_link) != 0 ||
        symlink(root_auth, fixture->auth_link) != 0 || write_config(fixture) != 0)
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

static int start_tetrisu(Fixture *fixture)
{
    int master = posix_openpt(O_RDWR | O_NOCTTY);
    if (master < 0 || grantpt(master) != 0 || unlockpt(master) != 0)
        return -1;
    char *slave_name = ptsname(master);
    int slave = slave_name ? open(slave_name, O_RDWR | O_NOCTTY) : -1;
    if (slave < 0)
    {
        close(master);
        return -1;
    }
    struct winsize ws = {.ws_row = 40, .ws_col = 120};
    (void)ioctl(slave, TIOCSWINSZ, &ws);
    int flags = fcntl(master, F_GETFL, 0);
    if (flags < 0 || fcntl(master, F_SETFL, flags | O_NONBLOCK) != 0)
    {
        close(slave);
        close(master);
        return -1;
    }

    fixture->client = fork();
    if (fixture->client == 0)
    {
        close(master);
        setsid();
        (void)ioctl(slave, TIOCSCTTY, 0);
        dup2(slave, STDIN_FILENO);
        dup2(slave, STDOUT_FILENO);
        dup2(slave, STDERR_FILENO);
        if (slave > STDERR_FILENO)
            close(slave);
        setenv("TERM", "xterm-256color", 1);
        setenv("TETRISH_ROOT", fixture->dir, 1);
        execl(fixture->tetrisu, "tetrisu", "127.0.0.1", (char *)NULL);
        _exit(127);
    }
    close(slave);
    fixture->pty_master = master;
    return fixture->client < 0 ? -1 : 0;
}

static void capture_output(Fixture *fixture, Journey *journey)
{
    for (;;)
    {
        char chunk[4096];
        ssize_t n = read(fixture->pty_master, chunk, sizeof chunk);
        if (n <= 0)
            return;
        size_t take = (size_t)n;
        if (take >= sizeof journey->data)
        {
            memcpy(journey->data, chunk + take - sizeof journey->data + 1,
                   sizeof journey->data - 1);
            journey->used = sizeof journey->data - 1;
        }
        else
        {
            if (journey->used + take >= sizeof journey->data)
            {
                size_t discard = journey->used + take - sizeof journey->data + 1;
                memmove(journey->data, journey->data + discard,
                        journey->used - discard);
                journey->used -= discard;
            }
            memcpy(journey->data + journey->used, chunk, take);
            journey->used += take;
        }
        journey->data[journey->used] = '\0';
    }
}

static int wait_for_text(Fixture *fixture, Journey *journey, const char *text,
                         int timeout_ms)
{
    long deadline = now_ms() + timeout_ms;
    while (now_ms() < deadline)
    {
        capture_output(fixture, journey);
        if (strstr(journey->data, text) != NULL)
            return 0;
        int status;
        if (waitpid(fixture->client, &status, WNOHANG) == fixture->client)
        {
            journey->client_status = status;
            fixture->client = -1;
            return -1;
        }
        pause_ms(10);
    }
    capture_output(fixture, journey);
    return strstr(journey->data, text) != NULL ? 0 : -1;
}

static int send_keys(Fixture *fixture, const char *keys)
{
    size_t length = strlen(keys);
    ssize_t n = write(fixture->pty_master, keys, length);
    return n == (ssize_t)length ? 0 : -1;
}

static int log_contains(const Fixture *fixture, const char *needle)
{
    FILE *log = fopen(fixture->log_path, "r");
    if (log == NULL)
        return 0;
    char line[1024];
    int found = 0;
    while (fgets(line, sizeof line, log) != NULL)
        if (strstr(line, needle) != NULL)
        {
            found = 1;
            break;
        }
    fclose(log);
    return found;
}

static int wait_for_log(const Fixture *fixture, const char *needle, int timeout_ms)
{
    long deadline = now_ms() + timeout_ms;
    while (now_ms() < deadline)
    {
        if (log_contains(fixture, needle))
            return 0;
        pause_ms(10);
    }
    return log_contains(fixture, needle) ? 0 : -1;
}

static int wait_for_exit(Fixture *fixture, Journey *journey, int timeout_ms)
{
    long deadline = now_ms() + timeout_ms;
    int status;
    while (now_ms() < deadline)
    {
        if (waitpid(fixture->client, &status, WNOHANG) == fixture->client)
        {
            journey->client_status = status;
            fixture->client = -1;
            return WIFEXITED(status) && WEXITSTATUS(status) == 0 ? 0 : -1;
        }
        pause_ms(10);
    }
    return -1;
}

static int run_playable_prefix(Fixture *fixture, Journey *journey)
{
    journey->phase = "launch tetrisu";
    if (start_tetrisu(fixture) != 0)
        return -1;
    if (wait_for_text(fixture, journey, "tetrisu - connect", SCREEN_TIMEOUT_MS) != 0)
        return -1;

    journey->phase = "secure connect";
    if (send_keys(fixture, "\r") != 0 ||
        wait_for_text(fixture, journey, "tetrisu - welcome", SCREEN_TIMEOUT_MS) != 0)
        return -1;

    journey->phase = "guest auth";
    if (send_keys(fixture, "\033OB\033OB\r") != 0 ||
        wait_for_text(fixture, journey, "tetrisu - lobby", SCREEN_TIMEOUT_MS) != 0)
        return -1;

    journey->phase = "join room";
    if (send_keys(fixture, "\r") != 0 ||
        wait_for_text(fixture, journey, "waiting for the game to begin",
                      SCREEN_TIMEOUT_MS) != 0)
        return -1;

    journey->phase = "start game";
    if (send_keys(fixture, "s") != 0 ||
        wait_for_text(fixture, journey, "a/d move", SCREEN_TIMEOUT_MS) != 0)
        return -1;
    journey->saw_game_screen = true;

    journey->phase = "observe pushed state and gravity";
    if (wait_for_text(fixture, journey, "SCORE ", SCREEN_TIMEOUT_MS) != 0 ||
        wait_for_text(fixture, journey, "LINES ", SCREEN_TIMEOUT_MS) != 0)
        return -1;
    journey->saw_state_render = true;
    pause_ms(1100); /* longer than one production gravity period */
    capture_output(fixture, journey);

    journey->phase = "move rotate soft and hard drop";
    if (send_keys(fixture, "adzs ") != 0 ||
        wait_for_log(fixture, "operation=push_request phase=complete method=STATE status=0",
                     SCREEN_TIMEOUT_MS) != 0)
        return -1;
    return 0;
}

static void force_game_over(Fixture *fixture, Journey *journey)
{
    journey->phase = "force game over";
    long deadline = now_ms() + GAMEOVER_TIMEOUT_MS;
    while (now_ms() < deadline && !journey->saw_game_over)
    {
        (void)send_keys(fixture, " ");
        capture_output(fixture, journey);
        if (strstr(journey->data, "Topped out") != NULL ||
            strstr(journey->data, "GAME OVER") != NULL)
            journey->saw_game_over = true;
        if (strstr(journey->data, "LINES 1") != NULL ||
            strstr(journey->data, "LINES 2") != NULL ||
            strstr(journey->data, "LINES 3") != NULL ||
            strstr(journey->data, "LINES 4") != NULL)
            journey->saw_line_update = true;
        pause_ms(40);
    }
    capture_output(fixture, journey);
    if (strstr(journey->data, "LINES 1") != NULL ||
        strstr(journey->data, "LINES 2") != NULL ||
        strstr(journey->data, "LINES 3") != NULL ||
        strstr(journey->data, "LINES 4") != NULL)
        journey->saw_line_update = true;
}

static int quit_cleanly(Fixture *fixture, Journey *journey)
{
    journey->phase = "leave room";
    journey->used = 0;
    journey->data[0] = '\0';
    if (wait_for_text(fixture, journey, "waiting for the game to begin",
                      SCREEN_TIMEOUT_MS) != 0 ||
        send_keys(fixture, "q") != 0)
        return -1;

    journey->phase = "return to lobby";
    journey->used = 0;
    journey->data[0] = '\0';
    if (wait_for_text(fixture, journey, "tetrisu - lobby", SCREEN_TIMEOUT_MS) != 0 ||
        send_keys(fixture, "q") != 0)
        return -1;

    journey->phase = "quit tetrisu";
    return wait_for_exit(fixture, journey, SCREEN_TIMEOUT_MS) == 0 ? 0 : -1;
}

int main(void)
{
    test_output_begin("test_playable_journey");
    Fixture fixture;
    Journey journey;
    memset(&journey, 0, sizeof journey);
    journey.phase = "fixture setup";
    journey.client_status = -1;

    int setup = fixture_start(&fixture);
    int prefix = setup == 0 ? run_playable_prefix(&fixture, &journey) : -1;
    if (prefix == 0)
        force_game_over(&fixture, &journey);
    int clean_quit = setup == 0 && fixture.client > 0 ? quit_cleanly(&fixture, &journey) : -1;
    int log_ok = setup == 0 &&
                 wait_for_log(&fixture,
                              "operation=handle_start phase=complete", SCREEN_TIMEOUT_MS) == 0 &&
                 wait_for_log(&fixture,
                              "operation=push_request phase=complete method=STATE status=0",
                              SCREEN_TIMEOUT_MS) == 0 &&
                 wait_for_log(&fixture,
                              "operation=handle_gameover phase=complete", SCREEN_TIMEOUT_MS) == 0;

    int playable = setup == 0 && prefix == 0 && journey.saw_game_screen &&
                   journey.saw_state_render && journey.saw_game_over && log_ok;
    if (playable)
        test_output_pass("secure playable journey reaches rendered game over");
    else
    {
        test_output_failure_detailf(__FILE__, __LINE__,
                                    "last phase=%s prefix=%d game=%d state=%d "
                                    "game_over=%d logs=%d",
                                    journey.phase, prefix, journey.saw_game_screen,
                                    journey.saw_state_render, journey.saw_game_over,
                                    log_ok);
        test_output_fail("secure playable journey reaches rendered game over");
    }

    if (clean_quit == 0)
        test_output_pass("q returns tetrisu to a clean process exit");
    else
    {
        test_output_failure_detailf(__FILE__, __LINE__,
                                    "last phase=%s after rendered game over "
                                    "client_status=%d",
                                    journey.phase, journey.client_status);
        test_output_fail("q returns tetrisu to a clean process exit");
    }

    /* This is deliberately bounded: production has no documented seed or board
     * fixture, so a line clear cannot be a reproducible checkoff assertion. */
    if (journey.saw_line_update)
        test_output_pass("deterministic line-clear and score update");
    else
    {
        test_output_failure_detail(
            "no deterministic seed or board-fixture seam made a line clear "
            "observable before the bounded game-over run", __FILE__, __LINE__);
        test_output_fail("deterministic line-clear and score update");
    }

    fixture_cleanup(&fixture);
    test_output_summary(3, (!playable) + (clean_quit != 0) +
                               (!journey.saw_line_update),
                        0);
    return playable && clean_quit == 0 && journey.saw_line_update ? 0 : 1;
}
