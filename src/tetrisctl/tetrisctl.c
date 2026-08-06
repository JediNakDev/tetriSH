/*
 * tetrisctl.c - admin CLI for a running tetrisd.
 *
 * Speaks HTTTP over the AF_UNIX control socket, never over the public TCP
 * port. That separation is the point: when the game port is saturated, this
 * still gets through, because it shares no socket, no thread and no queue with
 * it.
 *
 *   tetrisctl status                      uptime, session and room counts
 *   tetrisctl shutdown                    graceful stop
 *   tetrisctl rooms                       one line per room
 *   tetrisctl players                     one line per connected session
 *   tetrisctl kick <room> <player>        disconnect one player
 *
 *   --json          print the response body verbatim instead of formatting it
 *   --socket PATH   override the resolved socket path
 *
 * Exit codes are distinct so scripts can tell the cases apart: 0 success,
 * 1 the daemon refused (4xx/5xx), 2 usage error, 3 could not connect.
 *
 */

#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

#include "libhtttp/htttp.h"
#include "tetrisctl/control_plane.h"

#define EXIT_OK 0
#define EXIT_REFUSED 1
#define EXIT_USAGE 2
#define EXIT_NOCONN 3

/*
 * Give up on a daemon that accepted the connection and then went quiet.
 *
 * Without this the CLI blocks in read() forever: connect() succeeds as soon as
 * the listen backlog takes us, so a wedged admin thread produces a tetrisctl
 * that never prints anything and never exits. `tetrisctl shutdown` is the one
 * command that has to work when the rest of the server does not, so it must
 * fail loudly rather than hang.
 */
#define CTL_CLIENT_TIMEOUT_S 5

static void usage(void)
{
    fprintf(stderr, "usage: tetrisctl [--json] [--socket PATH] <command>\n"
                    "\n"
                    "commands:\n"
                    "  status                  uptime, sessions, rooms\n"
                    "  shutdown                stop the daemon gracefully\n"
                    "  rooms                   list active rooms\n"
                    "  players                 list connected players\n"
                    "  kick <room> <player>    disconnect one player\n");
}

/* ---- tiny JSON reader ---------------------------------------------------
 *
 * Enough to format the daemon's own replies and nothing more. The bodies it
 * reads are produced by ctl.c in this same directory, are flat, and contain no
 * nesting outside the arrays this walks by brace. A real parser would be more
 * code than every formatter here combined, for input that is not actually
 * arbitrary.
 *
 * A key it cannot find prints as an empty or default field rather than
 * failing, and --json always shows the untouched body - so a format change
 * degrades the output instead of hiding it.
 */

/* Find "key": and return the character after the colon, or NULL. */
static const char *find_key(const char *json, const char *key)
{
    char pat[64];
    snprintf(pat, sizeof pat, "\"%s\":", key);
    const char *p = strstr(json, pat);
    return p ? p + strlen(pat) : NULL;
}

static long json_int(const char *json, const char *key, long fallback)
{
    const char *p = find_key(json, key);
    return p ? strtol(p, NULL, 10) : fallback;
}

/* Copy a string value into out. Returns false if the key is missing. */
static bool json_str(const char *json, const char *key, char *out, size_t cap)
{
    const char *p = find_key(json, key);
    if (!p)
        return false;

    while (*p == ' ')
        p++;
    if (*p != '"')
        return false;
    p++;

    size_t o = 0;
    while (*p && *p != '"' && o + 1 < cap)
    {
        if (*p == '\\' && p[1])
            p++; /* keep escaped chars literal */
        out[o++] = *p++;
    }
    out[o] = '\0';
    return true;
}

static bool json_bool(const char *json, const char *key)
{
    const char *p = find_key(json, key);
    if (!p)
        return false;
    while (*p == ' ')
        p++;
    return strncmp(p, "true", 4) == 0;
}

/*
 * Walk a top-level array, handing each element to `fn`.
 *
 * Brace-depth counted rather than split on commas: a player name containing a
 * comma would otherwise cut a row in half.
 */
static void json_each(const char *json, void (*fn)(const char *, int),
                      int *count)
{
    const char *p = strchr(json, '[');
    if (!p)
        return;

    int depth = 0;
    const char *start = NULL;

    for (; *p; p++)
    {
        if (*p == '{')
        {
            if (depth++ == 0)
                start = p;
        }
        else if (*p == '}')
        {
            if (--depth == 0 && start)
            {
                char item[1024];
                size_t len = (size_t)(p - start) + 1;
                if (len >= sizeof item)
                    len = sizeof item - 1;
                memcpy(item, start, len);
                item[len] = '\0';
                fn(item, (*count)++);
                start = NULL;
            }
        }
        else if (*p == ']' && depth == 0)
        {
            break;
        }
    }
}

/* ---- formatters --------------------------------------------------------- */

static void print_uptime(long secs)
{
    if (secs < 60)
        printf("%lds", secs);
    else if (secs < 3600)
        printf("%ldm%02lds", secs / 60, secs % 60);
    else
        printf("%ldh%02ldm", secs / 3600, (secs % 3600) / 60);
}

static void format_status(const char *body)
{
    printf("uptime ");
    print_uptime(json_int(body, "uptime", 0));
    printf("  sessions %ld  rooms %ld\n", json_int(body, "sessions", 0),
           json_int(body, "rooms", 0));
}

static void room_row(const char *item, int index)
{
    if (index == 0)
        printf("%-5s %-10s %-8s %s\n", "ID", "PHASE", "MEMBERS", "OWNER");

    char phase[32] = "?";
    json_str(item, "phase", phase, sizeof phase);

    long owner = json_int(item, "owner", -1);
    char owner_s[16];
    if (owner < 0)
        snprintf(owner_s, sizeof owner_s, "-");
    else
        snprintf(owner_s, sizeof owner_s, "p%ld", owner);

    printf("%-5ld %-10s %-8ld %s\n", json_int(item, "id", 0), phase,
           json_int(item, "members", 0), owner_s);
}

static void player_row(const char *item, int index)
{
    if (index == 0)
        printf("%-6s %-7s %-8s %-6s %-8s %s\n", "ROOM", "PLAYER", "PID",
               "OWNER", "SCORE", "NAME");

    char name[64] = "";
    json_str(item, "name", name, sizeof name);

    long room = json_int(item, "room", -1);
    char room_s[16];
    if (room < 0)
        snprintf(room_s, sizeof room_s, "-");
    else
        snprintf(room_s, sizeof room_s, "%ld", room);

    printf("%-6s %-7ld %-8ld %-6s %-8ld %s\n", room_s,
           json_int(item, "player", 0), json_int(item, "pid", 0),
           json_bool(item, "owner") ? "yes" : "no", json_int(item, "score", 0),
           name);
}

static void format_list(const char *body, void (*row)(const char *, int),
                        const char *empty)
{
    int count = 0;
    json_each(body, row, &count);
    if (count == 0)
        printf("%s\n", empty);
}

/* ---- transport ---------------------------------------------------------- */

static int ctl_connect(const char *path)
{
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0)
    {
        perror("tetrisctl: socket");
        return -1;
    }

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof addr);
    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof addr.sun_path, "%s", path);

    struct timeval tv = {.tv_sec = CTL_CLIENT_TIMEOUT_S, .tv_usec = 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);

    if (connect(fd, (struct sockaddr *)&addr, sizeof addr) < 0)
    {
        /*
         * Print the path actually resolved, not the one configured. When the
         * daemon and the CLI disagree about where the socket is, the resolved
         * path is the only thing that reveals it - the configured value looks
         * correct on both sides.
         */
        fprintf(stderr, "tetrisctl: connect %s: %s\n", path, strerror(errno));
        fprintf(stderr, "           (is tetrisd running?)\n");
        close(fd);
        return -1;
    }
    return fd;
}

/* ---- main --------------------------------------------------------------- */

int main(int argc, char **argv)
{
    bool as_json = false;
    char sock[PATH_MAX] = "";
    const char *args[8];
    int n_args = 0;

    for (int i = 1; i < argc; i++)
    {
        if (strcmp(argv[i], "--json") == 0)
        {
            as_json = true;
        }
        else if (strcmp(argv[i], "--socket") == 0)
        {
            if (++i >= argc)
            {
                usage();
                return EXIT_USAGE;
            }
            snprintf(sock, sizeof sock, "%s", argv[i]);
        }
        else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0)
        {
            usage();
            return EXIT_OK;
        }
        else if (n_args < (int)(sizeof args / sizeof args[0]))
        {
            args[n_args++] = argv[i];
        }
    }

    if (n_args == 0)
    {
        usage();
        return EXIT_USAGE;
    }

    /*
     * Decide the verb before opening anything: an unknown command should cost
     * no connection, and a kick with missing arguments should fail here rather
     * than reach the daemon as a 400.
     */
    const char *cmd = args[0];
    const char *method;
    char path[HTTTP_MAX_PATH] = "/";

    if (strcmp(cmd, "status") == 0)
        method = "STATUS";
    else if (strcmp(cmd, "shutdown") == 0)
        method = "SHUTDOWN";
    else if (strcmp(cmd, "rooms") == 0)
        method = "ROOMS";
    else if (strcmp(cmd, "players") == 0)
        method = "PLAYERS";
    else if (strcmp(cmd, "reload") == 0)
        method = "RELOAD";
    else if (strcmp(cmd, "kick") == 0)
    {
        if (n_args != 3)
        {
            fprintf(stderr, "tetrisctl: kick needs <room> <player>\n");
            return EXIT_USAGE;
        }
        method = "KICK";
        snprintf(path, sizeof path, "/room/%s/player/%s", args[1], args[2]);
    }
    else
    {
        fprintf(stderr, "tetrisctl: unknown command '%s'\n", cmd);
        usage();
        return EXIT_USAGE;
    }

    if (sock[0] == '\0')
        ctl_socket_path(sock, sizeof sock);

    htttp_request_t req;
    memset(&req, 0, sizeof req);
    snprintf(req.method, sizeof req.method, "%s", method);
    snprintf(req.path, sizeof req.path, "%s", path);

    static uint8_t frame[CTL_MAX_FRAME];
    uint32_t len = sizeof frame;
    if (htttp_serialize_request(&req, frame, &len) != HTTTP_OK)
    {
        fprintf(stderr, "tetrisctl: could not build request\n");
        return EXIT_USAGE;
    }

    int fd = ctl_connect(sock);
    if (fd < 0)
        return EXIT_NOCONN;

    if (ctl_frame_write(fd, frame, len) != 0)
    {
        fprintf(stderr, "tetrisctl: send: %s\n", strerror(errno));
        close(fd);
        return EXIT_NOCONN;
    }

    uint32_t rlen = 0;
    if (ctl_frame_read(fd, frame, sizeof frame, &rlen) != 0)
    {
        if (errno == EAGAIN || errno == EWOULDBLOCK)
            fprintf(stderr,
                    "tetrisctl: tetrisd accepted but did not answer within "
                    "%ds (%s)\n",
                    CTL_CLIENT_TIMEOUT_S, sock);
        else
            fprintf(stderr, "tetrisctl: no reply from tetrisd\n");
        close(fd);
        return EXIT_NOCONN;
    }
    close(fd);

    htttp_response_t res;
    if (htttp_parse_response(frame, rlen, &res) != HTTTP_OK)
    {
        fprintf(stderr, "tetrisctl: malformed reply\n");
        return EXIT_REFUSED;
    }

    /* The body is not NUL-terminated on the wire - it points into `frame`. */
    static char body[CTL_MAX_FRAME];
    uint32_t blen = res.body_len < sizeof body - 1 ? res.body_len
                                                   : (uint32_t)sizeof body - 1;
    if (res.body != NULL && blen > 0)
        memcpy(body, res.body, blen);
    body[blen] = '\0';

    if (res.status < 200 || res.status >= 300)
    {
        char msg[256] = "";
        const char *reason = htttp_reason(res.status);
        if (json_str(body, "error", msg, sizeof msg))
            fprintf(stderr, "tetrisctl: %d %s\n", res.status, msg);
        else
            fprintf(stderr, "tetrisctl: %d %s\n", res.status,
                    reason ? reason : "");
        return EXIT_REFUSED;
    }

    if (as_json)
    {
        printf("%s\n", body);
        return EXIT_OK;
    }

    if (strcmp(cmd, "status") == 0)
        format_status(body);
    else if (strcmp(cmd, "rooms") == 0)
        format_list(body, room_row, "no rooms");
    else if (strcmp(cmd, "players") == 0)
        format_list(body, player_row, "no players connected");
    else if (strcmp(cmd, "shutdown") == 0)
        printf("tetrisd shutting down\n");
    else if (strcmp(cmd, "kick") == 0)
        printf("kicked room %s player %s\n", args[1], args[2]);
    else
        printf("%s\n", body);

    return EXIT_OK;
}
