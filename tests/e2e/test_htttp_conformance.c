/* HTTTP conformance at the production boundary: a real tetrisd and a real
 * secure session. Requests use the public serializer unless malformed bytes
 * are the thing under test. */
#define _DARWIN_C_SOURCE

#include <arpa/inet.h>
#include <errno.h>
#include <limits.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "libhtttp/htttp.h"
#include "libtetrissh/tetrissh.h"
#include "test_output.h"

#define START_TIMEOUT_MS 3000
#define MESSAGE_TIMEOUT_MS 1000
#define TEST_DEADLINE_S 30

typedef struct
{
    char root[PATH_MAX];
    char dir[PATH_MAX];
    char rc[PATH_MAX];
    char ctl[PATH_MAX];
    char ca[PATH_MAX];
    char daemon[PATH_MAX];
    int port;
    pid_t pid;
} fixture_t;

typedef struct
{
    int fd;
    session_t session;
} peer_t;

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
    struct sockaddr_in addr = {.sin_family = AF_INET,
                               .sin_addr.s_addr = htonl(0x7f000001U),
                               .sin_port = 0};
    socklen_t len = sizeof addr;
    if (fd < 0 || bind(fd, (struct sockaddr *)&addr, sizeof addr) != 0 ||
        getsockname(fd, (struct sockaddr *)&addr, &len) != 0)
    {
        if (fd >= 0)
            close(fd);
        return -1;
    }
    int port = ntohs(addr.sin_port);
    close(fd);
    return port;
}

static void fixture_stop(fixture_t *fixture)
{
    if (fixture->pid > 0)
    {
        kill(fixture->pid, SIGTERM);
        long deadline = now_ms() + START_TIMEOUT_MS;
        while (waitpid(fixture->pid, NULL, WNOHANG) == 0 && now_ms() < deadline)
            pause_ms(10);
        if (waitpid(fixture->pid, NULL, WNOHANG) == 0)
        {
            kill(fixture->pid, SIGKILL);
            while (waitpid(fixture->pid, NULL, 0) < 0)
                ;
        }
    }
    unlink(fixture->ctl);
    unlink(fixture->rc);
    rmdir(fixture->dir);
    fixture->pid = -1;
    if (active_fixture == fixture)
        active_fixture = NULL;
}

static int fixture_start(fixture_t *fixture)
{
    struct stat st;
    memset(fixture, 0, sizeof *fixture);
    fixture->pid = -1;
    fixture->port = reserve_port();
    CHECK(fixture->port > 0 && getcwd(fixture->root, sizeof fixture->root),
          "fixture root");
    snprintf(fixture->dir, sizeof fixture->dir, "/tmp/tetrish-htttp-XXXXXX");
    CHECK(mkdtemp(fixture->dir) != NULL, "fixture directory");
    snprintf(fixture->rc, sizeof fixture->rc, "%s/.tetrishrc", fixture->dir);
    snprintf(fixture->ctl, sizeof fixture->ctl, "%s/tetrisd.ctl", fixture->dir);
    snprintf(fixture->ca, sizeof fixture->ca, "%s/auth/cacsertificate.crt",
             fixture->root);
    snprintf(fixture->daemon, sizeof fixture->daemon, "%s/bin/tetrisd",
             fixture->root);
    FILE *file = fopen(fixture->rc, "w");
    CHECK(file != NULL, "config file");
    int written = fprintf(file,
                          "listen_port = %d\nctl_ipc = %s\n"
                          "log_ipc = %s/log.sock\nlog_db = off\n"
                          "cert_path = auth/server_signed.crt\n"
                          "key_path = auth/private_key.pem\n",
                          fixture->port, fixture->ctl, fixture->dir);
    CHECK(written > 0 && fclose(file) == 0, "config write");

    fixture->pid = fork();
    CHECK(fixture->pid >= 0, "fork tetrisd");
    if (fixture->pid == 0)
    {
        setenv("TETRISH_ROOT", fixture->dir, 1);
        execl(fixture->daemon, "tetrisd", (char *)NULL);
        _exit(127);
    }
    active_fixture = fixture;
    long deadline = now_ms() + START_TIMEOUT_MS;
    while (now_ms() < deadline)
    {
        if (lstat(fixture->ctl, &st) == 0 && S_ISSOCK(st.st_mode))
            return 0;
        pause_ms(10);
    }
    fixture_stop(fixture);
    return -1;
}

static void peer_close(peer_t *peer)
{
    if (peer->fd >= 0)
    {
        session_close(&peer->session);
        close(peer->fd);
    }
    peer->fd = -1;
}

static int peer_connect(peer_t *peer, const fixture_t *fixture)
{
    struct sockaddr_in addr = {.sin_family = AF_INET,
                               .sin_port = htons((unsigned short)fixture->port),
                               .sin_addr.s_addr = htonl(0x7f000001U)};
    memset(peer, 0, sizeof *peer);
    peer->fd = socket(AF_INET, SOCK_STREAM, 0);
    if (peer->fd < 0 ||
        connect(peer->fd, (struct sockaddr *)&addr, sizeof addr) != 0 ||
        session_connect(&peer->session, peer->fd, fixture->ca) != SESSION_OK)
    {
        peer_close(peer);
        return -1;
    }
    return 0;
}

static int send_request(peer_t *peer, const char *method, const char *path,
                        const char *player_id, const char *type,
                        const uint8_t *body, uint32_t body_len)
{
    htttp_request_t request;
    uint8_t wire[HTTTP_MAX_FRAME];
    uint32_t length = sizeof wire;

    memset(&request, 0, sizeof request);
    snprintf(request.method, sizeof request.method, "%s", method);
    snprintf(request.path, sizeof request.path, "%s", path);
    if (player_id != NULL &&
        htttp_header_set(request.headers, &request.n_headers, "Player-Id",
                         player_id) != HTTTP_OK)
        return -1;
    if (type != NULL &&
        htttp_header_set(request.headers, &request.n_headers, "Content-Type",
                         type) != HTTTP_OK)
        return -1;
    request.body = body;
    request.body_len = body_len;
    return htttp_serialize_request(&request, wire, &length) == HTTTP_OK &&
                   session_send(&peer->session, wire, length) == SESSION_OK
               ? 0
               : -1;
}

static int receive_frame(peer_t *peer, uint8_t *wire, uint32_t *length,
                         int timeout_ms)
{
    struct pollfd pollfd = {.fd = peer->fd, .events = POLLIN};
    if (poll(&pollfd, 1, timeout_ms) != 1)
        return -1;
    return session_recv(&peer->session, wire, length) == SESSION_OK ? 0 : -1;
}

static int valid_response(const htttp_response_t *response)
{
    const char *date = htttp_header_get(response->headers, response->n_headers,
                                        "Date");
    struct tm parsed;
    char *end;

    if (date == NULL)
        return 0;
    memset(&parsed, 0, sizeof parsed);
    end = strptime(date, "%a, %d %b %Y %H:%M:%S GMT", &parsed);
    if (end == NULL || *end != '\0')
        return 0;
    if (response->body_len > 0)
    {
        const char *length = htttp_header_get(response->headers,
                                              response->n_headers,
                                              "Content-Length");
        if (length == NULL)
            return 0;
        char *number_end;
        errno = 0;
        unsigned long parsed_length = strtoul(length, &number_end, 10);
        return errno == 0 && number_end != length && *number_end == '\0' &&
               parsed_length == response->body_len;
    }
    return htttp_header_get(response->headers, response->n_headers,
                            "Content-Length") == NULL;
}

static int expect_response(peer_t *peer, int status)
{
    uint8_t wire[SESSION_MAX_FRAME];
    uint32_t length = sizeof wire;
    htttp_response_t response;

    if (receive_frame(peer, wire, &length, MESSAGE_TIMEOUT_MS) != 0 ||
        htttp_parse_response(wire, length, &response) != HTTTP_OK)
        return -1;
    return response.status == status && valid_response(&response) ? 0 : -1;
}

static int expect_request(peer_t *peer, const char *method,
                          const char *content_type)
{
    uint8_t wire[SESSION_MAX_FRAME];
    uint32_t length = sizeof wire;
    htttp_request_t request;
    const char *type;
    const char *content_length;

    if (receive_frame(peer, wire, &length, MESSAGE_TIMEOUT_MS) != 0 ||
        htttp_parse_request(wire, length, &request) != HTTTP_OK)
        return -1;
    type = htttp_header_get(request.headers, request.n_headers, "Content-Type");
    content_length = htttp_header_get(request.headers, request.n_headers,
                                      "Content-Length");
    if (strcmp(request.method, method) != 0 || type == NULL ||
        strcmp(type, content_type) != 0)
        return -1;
    if (request.body_len == 0)
        return content_length == NULL ? 0 : -1;
    if (content_length == NULL)
        return -1;
    char *number_end;
    errno = 0;
    unsigned long parsed_length = strtoul(content_length, &number_end, 10);
    return errno == 0 && number_end != content_length && *number_end == '\0' &&
                   parsed_length == request.body_len
               ? 0
               : -1;
}

static int authenticate_guest(peer_t *peer)
{
    return send_request(peer, "GUEST", "/auth", NULL, NULL, NULL, 0) == 0 &&
                   expect_response(peer, 200) == 0
               ? 0
               : -1;
}

static int test_happy_path_headers_and_state(void)
{
    fixture_t fixture;
    peer_t peer = {.fd = -1};
    static const char *const methods[] = {"MOVE", "MOVE", "ROTATE", "ROTATE",
                                          "DROP", "DROP"};
    static const char *const bodies[] = {"LEFT", "RIGHT", "CW", "CCW", "SOFT",
                                         "HARD"};

    CHECK(fixture_start(&fixture) == 0 && peer_connect(&peer, &fixture) == 0,
          "start production session");
    CHECK(authenticate_guest(&peer) == 0, "GUEST 200 with Date");
    CHECK(send_request(&peer, "JOIN", "/room/0", "0", NULL, NULL, 0) == 0,
          "JOIN request");
    CHECK(expect_response(&peer, 201) == 0, "JOIN creates with 201");
    CHECK(expect_request(&peer, "UPD_SESSION", "application/tetris-state") == 0,
          "JOIN pushes typed session state");
    CHECK(send_request(&peer, "START", "/room/1", "0", NULL, NULL, 0) == 0,
          "START request");
    CHECK(expect_request(&peer, "UPD_SESSION", "application/tetris-state") == 0,
          "START pushes session state");
    CHECK(expect_request(&peer, "STATE", "application/tetris-state") == 0,
          "START pushes STATE with typed body");
    for (size_t i = 0; i < sizeof methods / sizeof methods[0]; i++)
    {
        CHECK(send_request(&peer, methods[i], "/room/1/player/0", "0",
                           "application/tetris-command",
                           (const uint8_t *)bodies[i],
                           (uint32_t)strlen(bodies[i])) == 0,
              "command request");
        CHECK(expect_request(&peer, "STATE", "application/tetris-state") == 0,
              "action updates STATE");
    }
    CHECK(send_request(&peer, "LEAVE", "/room/1", "0", NULL, NULL, 0) == 0,
          "LEAVE request");
    CHECK(expect_request(&peer, "UPD_SESSION", "application/tetris-state") ==
              0,
          "LEAVE pushes typed session state");
    peer_close(&peer);
    fixture_stop(&fixture);
    return 0;
}

static int test_reachable_error_statuses(void)
{
    fixture_t fixture;
    peer_t peer = {.fd = -1};

    CHECK(fixture_start(&fixture) == 0 && peer_connect(&peer, &fixture) == 0,
          "start production session");
    CHECK(send_request(&peer, "MOVE", "/room/1/player/0", NULL,
                       "application/tetris-command", (const uint8_t *)"LEFT",
                       4) == 0 && expect_response(&peer, 401) == 0,
          "pre-auth action is 401");
    CHECK(authenticate_guest(&peer) == 0, "guest authentication");
    /* The listener's registration message crosses a separate socketpair from
     * the client handshake. Let the admin own this session before testing an
     * admin-routed refusal, rather than turning that startup race into 404. */
    pause_ms(50);
    CHECK(send_request(&peer, "START", "/room/0", "0", NULL, NULL, 0) == 0 &&
              expect_response(&peer, 409) == 0,
          "START outside a room is 409");
    CHECK(send_request(&peer, "JOIN", "/wrong", "0", NULL, NULL, 0) == 0 &&
              expect_response(&peer, 404) == 0,
          "wrong JOIN path is 404");
    CHECK(send_request(&peer, "JOIN", "/room/0", "0", NULL, NULL, 0) == 0 &&
              expect_response(&peer, 201) == 0 &&
              expect_request(&peer, "UPD_SESSION", "application/tetris-state") ==
                  0,
          "joined room");
    CHECK(send_request(&peer, "START", "/room/1", "7", NULL, NULL, 0) == 0 &&
              expect_response(&peer, 403) == 0,
          "wrong player identity is 403");
    peer_close(&peer);
    fixture_stop(&fixture);
    return 0;
}

/* The specified command header and malformed-HTTTP response are deliberately
 * red today. Both waits are poll-bounded, so missing dispatcher responses
 * cannot hang the e2e profile. */
static int test_required_header_is_rejected(void)
{
    fixture_t fixture;
    peer_t peer = {.fd = -1};

    CHECK(fixture_start(&fixture) == 0 && peer_connect(&peer, &fixture) == 0,
          "start production session");
    CHECK(authenticate_guest(&peer) == 0, "guest authentication");
    CHECK(send_request(&peer, "JOIN", "/room/0", "0", NULL, NULL, 0) == 0 &&
              expect_response(&peer, 201) == 0 &&
              expect_request(&peer, "UPD_SESSION", "application/tetris-state") ==
                  0,
          "joined room");
    CHECK(send_request(&peer, "START", "/room/1", "0", NULL, NULL, 0) == 0 &&
              expect_request(&peer, "UPD_SESSION", "application/tetris-state") ==
                  0 &&
              expect_request(&peer, "STATE", "application/tetris-state") == 0,
          "started game before command-header check");
    CHECK(send_request(&peer, "MOVE", "/room/1/player/0", "0", NULL,
                       (const uint8_t *)"LEFT", 4) == 0 &&
              expect_response(&peer, 400) == 0,
          "action without Content-Type is 400");
    peer_close(&peer);
    fixture_stop(&fixture);
    return 0;
}

static int test_malformed_frame_is_rejected(void)
{
    fixture_t fixture;
    peer_t peer = {.fd = -1};
    static const uint8_t malformed[] = "BROKEN\r\n\r\n";

    CHECK(fixture_start(&fixture) == 0 && peer_connect(&peer, &fixture) == 0,
          "start production session");
    CHECK(authenticate_guest(&peer) == 0, "guest authentication");
    CHECK(session_send(&peer.session, malformed, sizeof malformed - 1) ==
              SESSION_OK &&
              expect_response(&peer, 400) == 0,
          "malformed post-auth HTTTP is 400");
    peer_close(&peer);
    fixture_stop(&fixture);
    return 0;
}

static void run(const char *name, int (*test)(void), int *failed)
{
    int result = test();
    if (active_fixture != NULL)
        fixture_stop(active_fixture);
    if (result == 0)
        test_output_pass(name);
    else
    {
        test_output_fail(name);
        (*failed)++;
    }
}

int main(void)
{
    int failed = 0;
    alarm(TEST_DEADLINE_S);
    test_output_begin("test_htttp_conformance");
    run("secure happy path validates command and STATE headers",
        test_happy_path_headers_and_state, &failed);
    run("secure dispatcher reaches 401, 403, 404, 409, and 201",
        test_reachable_error_statuses, &failed);
    run("required command headers are rejected", test_required_header_is_rejected,
        &failed);
    run("malformed HTTTP is rejected", test_malformed_frame_is_rejected,
        &failed);
    alarm(0);
    test_output_summary(4, failed, 0);
    return failed == 0 ? 0 : 1;
}
