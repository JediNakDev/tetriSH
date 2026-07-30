/*
 * tetrisu.c - terminal game client.
 *
 * Mirror of a server session: it CONNECTS to tetrisd, runs the tetrissh
 * handshake, then loops - sending the player's commands as htttp requests and
 * receiving the server's UPD_GAME / UPD_SESSION pushes (also requests).
 *
 * Author: Phatsakorn Ukanchanakitti
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <signal.h>
#include <termios.h>
#include <unistd.h>
#include <poll.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>

#include "libtetrissh/tetrissh.h"
#include "libhtttp/htttp.h"
#include "libcommon/gamestate.h"

#define CA_PATH "auth/cacsertificate.crt"   /* TODO: from .tetrishrc; cwd-relative */

/* Connect a TCP socket to the server. Returns the fd, or -1 on failure. */
static int make_connect_socket(const char *ip, int port) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) { perror("socket"); return -1; }

    struct sockaddr_in srv;
    memset(&srv, 0, sizeof srv);
    srv.sin_family = AF_INET;
    srv.sin_port   = htons((unsigned short)port);
    if (inet_pton(AF_INET, ip, &srv.sin_addr) != 1) {   /* "1.2.3.4" -> binary */
        fprintf(stderr, "bad server ip: %s\n", ip);
        close(fd);
        return -1;
    }

    if (connect(fd, (struct sockaddr *)&srv, sizeof srv) < 0) {
        perror("connect");
        close(fd);
        return -1;
    }
    return fd;
}

/* Send one command to the server as an htttp request (method + optional body).
 * Commands: JOIN/LEAVE/START/MOVE/ROTATE/DROP/HOLD (see htttp.md). */
static int send_cmd(session_t *sh, const char *method, const char *path,
                    const uint8_t *body, uint32_t body_len) {
    htttp_request_t req;
    memset(&req, 0, sizeof req);
    snprintf(req.method, sizeof req.method, "%s", method);
    snprintf(req.path,   sizeof req.path,   "%s", path);
    req.body     = body;
    req.body_len = body_len;

    uint8_t out[SESSION_MAX_FRAME];
    uint32_t out_len = sizeof out;
    if (htttp_serialize_request(&req, out, &out_len) != HTTTP_OK)
        return -1;
    return session_send(sh, out, out_len);
}

/* Send a command whose body is a single flag byte (0/1). */
static void send_flag(session_t *sh, const char *method, const char *path, uint8_t v) {
    send_cmd(sh, method, path, &v, 1);
}

/* ---- terminal raw mode (keys register instantly, no Enter / no echo) ---- */

static struct termios g_orig_termios;

static void tty_restore(void) {
    tcsetattr(STDIN_FILENO, TCSANOW, &g_orig_termios);
}

static void tty_raw(void) {
    tcgetattr(STDIN_FILENO, &g_orig_termios);
    atexit(tty_restore);                       /* restore on normal exit */
    struct termios raw = g_orig_termios;
    raw.c_lflag &= ~(ECHO | ICANON);           /* no echo, char-at-a-time */
    /* ISIG left on so Ctrl-C still quits. */
    tcsetattr(STDIN_FILENO, TCSANOW, &raw);
}

/* Arrow keys arrive as the 3-byte escape sequence ESC '[' <A|B|C|D>; give them
 * sentinel codes above the byte range so they don't clash with real chars. */
enum { KEY_UP = 1000, KEY_DOWN, KEY_LEFT, KEY_RIGHT };

/* Read one keypress and send the matching command. Returns 1 to quit ('q'). */
static int handle_input(session_t *sh) {
    uint8_t k[8];
    ssize_t n = read(STDIN_FILENO, k, sizeof k);
    if (n <= 0) return 0;

    int key;
    if (n >= 3 && k[0] == 27 && k[1] == '[') {     /* escape sequence -> arrow */
        switch (k[2]) {
            case 'A': key = KEY_UP;    break;
            case 'B': key = KEY_DOWN;  break;
            case 'C': key = KEY_RIGHT; break;
            case 'D': key = KEY_LEFT;  break;
            default:  return 0;
        }
    } else {
        key = k[0];                                 /* a normal character */
    }

    switch (key) {
        case 'a': case KEY_LEFT:
            send_flag(sh, "MOVE", "/", 0);      break;   /* left  */
        case 'd': case KEY_RIGHT:
            send_flag(sh, "MOVE", "/", 1);      break;   /* right */
        case 'z':
            send_flag(sh, "ROTATE", "/", 0);    break;   /* rotate left  */
        case KEY_UP:
            send_flag(sh, "ROTATE", "/", 1);    break;   /* rotate right */
        case 's': case KEY_DOWN:
            send_flag(sh, "DROP", "/", 0);      break;   /* soft drop */
        case ' ':
            send_flag(sh, "DROP", "/", 1);      break;   /* hard drop */
        case 'c':
            send_cmd(sh, "HOLD", "/", NULL, 0); break;   /* hold */
        case 'q':
            return 1;                                             /* quit */
        default:
            break;
        /* TODO: lobby keys - JOIN / LEAVE / START (need bindings + room id entry). */
    }
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 3) {
        fprintf(stderr, "usage: %s <server-ip> <port>\n", argv[0]);
        return 1;
    }
    const char *ip   = argv[1];
    int         port = atoi(argv[2]);

    /* A dead server socket must not kill us with SIGPIPE on session_send. */
    signal(SIGPIPE, SIG_IGN);

    int fd = make_connect_socket(ip, port);
    if (fd < 0) return 1;

    /* --- handshake (libtetrissh client side) --- */
    session_t sh;
    if (session_connect(&sh, fd, CA_PATH) != SESSION_OK) {
        fprintf(stderr, "handshake failed\n");
        close(fd);
        return 1;
    }

    tty_raw();   /* switch from line mode to single-keypress input for the game controls */

    /* --- main loop: keyboard input + server pushes --- */
    uint8_t buf[SESSION_MAX_FRAME];
    for (;;) {
        struct pollfd pfds[2];
        pfds[0].fd = STDIN_FILENO; pfds[0].events = POLLIN; pfds[0].revents = 0;
        pfds[1].fd = fd;           pfds[1].events = POLLIN; pfds[1].revents = 0;

        if (poll(pfds, 2, -1) < 0) {
            if (errno == EINTR) continue;
            perror("poll");
            break;
        }

        /* (1) keyboard -> command request to the server */
        if (pfds[0].revents & POLLIN) {
            if (handle_input(&sh))
                break;   /* player pressed quit */
        }

        /* (2) server push -> update the local view */
        if (pfds[1].revents & POLLIN) {
            uint32_t len = sizeof buf;
            int rc = session_recv(&sh, buf, &len);
            if (rc == SESSION_OK) {
                htttp_request_t req;
                if (htttp_parse_request(buf, len, &req) == HTTTP_OK) {
                    /* TODO: dispatch by req.method:
                     *   "UPD_GAME"    -> decode GameState from body -> render board
                     *   "UPD_SESSION" -> decode SessionState -> lobby / result UI
                     * (body format must match the server's session_push_game.) */
                }
            } else if (rc == SESSION_ERR_IO || rc == SESSION_ERR_TOOBIG) {
                break;   /* server closed or stream desynced */
            }
        }
        if (pfds[1].revents & (POLLHUP | POLLERR))
            break;   /* server disconnected */
    }

    session_close(&sh);
    close(fd);
    return 0;
}
