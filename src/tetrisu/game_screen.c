/*
 * game_screen.c - live gameplay screen (ncurses board renderer + real-time loop).
 *
 * Author: Phatsakorn Ukanchanakitti
 */

#include <ncurses.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <poll.h>

#include "tetrisu/game_screen.h"
#include "tetrisu/render.h"          /* render_game */
#include "libhtttp/htttp.h"
#include "libcommon/gamestate.h"

/* ---- networking (send one command) -------------------------------------- */

static void send_cmd(session_t *sh, const char *method, const uint8_t *body,
                     uint32_t body_len) {
    htttp_request_t req;
    memset(&req, 0, sizeof req);
    snprintf(req.method, sizeof req.method, "%s", method);
    snprintf(req.path,   sizeof req.path,   "/");
    req.body     = body;
    req.body_len = body_len;

    uint8_t out[SESSION_MAX_FRAME];
    uint32_t out_len = sizeof out;
    if (htttp_serialize_request(&req, out, &out_len) == HTTTP_OK)
        session_send(sh, out, out_len);
}

static void send_flag(session_t *sh, const char *method, uint8_t v) {
    send_cmd(sh, method, &v, 1);
}

/* ---- input -------------------------------------------------------------- */

/* Map a key to a command. Returns 1 to leave the game screen ('q'). */
static int handle_key(session_t *sh, int c) {
    switch (c) {
        case 'a': case KEY_LEFT:  send_flag(sh, "MOVE",   0); break;
        case 'd': case KEY_RIGHT: send_flag(sh, "MOVE",   1); break;
        case 'z':                 send_flag(sh, "ROTATE", 0); break;
        case KEY_UP:              send_flag(sh, "ROTATE", 1); break;
        case 's': case KEY_DOWN:  send_flag(sh, "DROP",   0); break;
        case ' ':                 send_flag(sh, "DROP",   1); break;
        case 'c':                 send_cmd (sh, "HOLD", NULL, 0); break;
        case 'q':                 return 1;
        default: break;
    }
    return 0;
}

/* ---- the screen --------------------------------------------------------- */

void screen_game(session_t *sh, int sock_fd) {
    curs_set(0);
    keypad(stdscr, TRUE);
    nodelay(stdscr, TRUE);              /* getch() returns ERR when no key */
    /* colours are initialised lazily by render_game */

    GameState g;
    memset(&g, 0, sizeof g);            /* blank board until the first push */

    uint8_t buf[SESSION_MAX_FRAME];
    int running = 1;

    render_game(&g);
    while (running) {
        struct pollfd pfds[2];
        pfds[0].fd = STDIN_FILENO; pfds[0].events = POLLIN; pfds[0].revents = 0;
        pfds[1].fd = sock_fd;      pfds[1].events = POLLIN; pfds[1].revents = 0;

        if (poll(pfds, 2, 100) < 0) {   /* 100ms cap so we still redraw */
            if (errno == EINTR) continue;
            break;
        }

        /* keyboard */
        if (pfds[0].revents & POLLIN) {
            int c;
            while ((c = getch()) != ERR)      /* drain all pending keys */
                if (handle_key(sh, c)) running = 0;
        }

        /* server push */
        if (pfds[1].revents & POLLIN) {
            uint32_t len = sizeof buf;
            int rc = session_recv(sh, buf, &len);
            if (rc == SESSION_OK) {
                htttp_request_t req;
                if (htttp_parse_request(buf, len, &req) == HTTTP_OK
                    && strcmp(req.method, "UPD_GAME") == 0
                    && req.body_len == sizeof(GameState)) {
                    /* ASSUMPTION: body is the raw GameState (confirm format). */
                    memcpy(&g, req.body, sizeof g);
                }
                /* TODO: UPD_SESSION / result handling -> leave to lobby. */
            } else if (rc == SESSION_ERR_IO || rc == SESSION_ERR_TOOBIG) {
                running = 0;              /* server gone */
            }
        }
        if (pfds[1].revents & (POLLHUP | POLLERR))
            running = 0;

        render_game(&g);
    }

    nodelay(stdscr, FALSE);              /* restore blocking input for the menu */
}
