/*
 * session.c - one client's game session.
 *
 * Its own binary: tetrisd forks and execs it per client, passing the accepted
 * socket's fd as argv[1]. Runs the game for that one client, then exits.
 *
 * Layering (bottom to top):
 *   libtetrissh  - encrypted, authenticated frames  (session_accept/recv/send)
 *   libhtttp     - frame bytes <-> request struct    (htttp_parse_request)
 *   this file    - dispatch method -> brain / admin  (the app logic)
 *   libtetrisbrain - the game rules
 *
 * Author: Phatsakorn Ukanchanakitti
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <signal.h>
#include <time.h>
#include <poll.h>
#include <unistd.h>

#include "tetrisd/session.h"
#include "tetrisd/adminmsg.h"
#include "libtetrisbrain/tetrisbrain.h"
#include "libtetrissh/tetrissh.h"
#include "libhtttp/htttp.h"

/* Gravity clock: the brain advances one tick per TICK_MS of real time. */
#define TICK_HZ 20
#define TICK_MS (1000 / TICK_HZ)   /* 50 ms */

/* Monotonic millisecond clock (immune to wall-clock changes). */
static long now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}

/* One AdminMsg to/from the admin thread over the socketpair. SOCK_DGRAM keeps
 * message boundaries: one write == one read. Return 0 on success, -1 else. */
static int admin_send(int admin_fd, const AdminMsg *m) {
    return write(admin_fd, m, sizeof *m) == (ssize_t)sizeof *m ? 0 : -1;
}
static int admin_recv(int admin_fd, AdminMsg *m) {
    return read(admin_fd, m, sizeof *m) == (ssize_t)sizeof *m ? 0 : -1;
}

/* Fresh session: connected, but not in a room and not playing yet. */
static void session_reset(Session *s, int client_fd, int admin_fd) {
    s->client_fd         = client_fd;
    s->admin_fd          = admin_fd;
    s->session.phase     = SESSION_IDLE;
    s->session.room_id   = ROOM_NONE;
    s->session.player_id = 0;
    s->session.is_owner  = false;

    /* The board is only initialised once the room starts (START), so every
     * player in the room gets the same seed and piece sequence. */
}

/* The room started: seed comes from the admin thread, shared by all players. */
static void session_start_game(Session *s, unsigned seed) {
    tetrisbrain_init(&s->game, seed);
    s->session.phase = SESSION_PLAYING;
}

/* Value of the request's first body byte as an int (0..255). Empty body -> 0.
 * Serves every single-byte argument: MOVE/ROTATE/DROP flags and JOIN room id. */
static int body_byte(const htttp_request_t *req) {
    if (!req->body || req->body_len < 1) return 0;
    return (unsigned char)req->body[0];
}

/*
 * Route one parsed request. Method names are from htttp.md; the argument
 * encoding (where dir/type/roomid live in the request) is left as TODO until
 * confirmed with the client author.
 */
static void session_dispatch(Session *s, const htttp_request_t *req) {
    const char *m = req->method;

    /* --- gameplay: only valid once a game is running --- */
    if (s->session.phase == SESSION_PLAYING) {
        if (strcmp(m, "MOVE") == 0) {
            int dir = body_byte(req);                  /* 0=left, 1=right */
            tetrisbrain_input(&s->game, dir ? MOVE_RIGHT : MOVE_LEFT);
            return;
        }
        if (strcmp(m, "ROTATE") == 0) {
            int dir = body_byte(req);                  /* 0=left, 1=right */
            tetrisbrain_input(&s->game, dir ? MOVE_ROT_RIGHT : MOVE_ROT_LEFT);
            return;
        }
        if (strcmp(m, "DROP") == 0) {
            int type = body_byte(req);                 /* 0=soft, 1=hard */
            tetrisbrain_input(&s->game, type ? MOVE_HARD_DROP : MOVE_SOFT_DROP);
            return;
        }
        if (strcmp(m, "HOLD") == 0) {
            tetrisbrain_input(&s->game, HOLD);         /* HOLD() takes no argument */
            return;
        }
    }

    /* --- room control: forwarded to the admin thread over the socketpair --- */
    if (strcmp(m, "JOIN") == 0) {
        /* htttp.md: roomid 0=new, >0=that room. One raw byte (0..255). */
        AdminMsg out = { .type = ADMIN_JOIN, .room_id = body_byte(req) };
        admin_send(s->admin_fd, &out);
        /* admin replies with ADMIN_SESSION; handled in the main loop. */
        return;
    }
    if (strcmp(m, "LEAVE") == 0) {
        AdminMsg out = { .type = ADMIN_LEAVE };
        admin_send(s->admin_fd, &out);
        return;
    }
    if (strcmp(m, "START") == 0) {
        AdminMsg out = { .type = ADMIN_START };
        admin_send(s->admin_fd, &out);
        /* admin replies with ADMIN_SEED -> session_start_game(s, seed). */
        return;
    }

    /* Unknown / not-valid-in-this-phase method.
     * Error responses are out of scope per htttp.md, so ignore for now. */
}

/* Apply one message from the admin thread. */
static void session_handle_admin(Session *s, const AdminMsg *m) {
    switch (m->type) {
        case ADMIN_SESSION:
            s->session = m->session;   /* new phase / room / owner */
            /* TODO: push UPD_SESSION to the client. */
            break;
        case ADMIN_SEED:
            session_start_game(s, m->seed);
            break;
        case ADMIN_RECV_GARBAGE:
            /* TODO: add m->lines garbage rows to s->game. Needs a garbage
             * function in libtetrisbrain (not implemented yet). */
            break;
        case ADMIN_RESULT:
            /* Room finished; m->winner = winning player_id. Back to the lobby. */
            s->session.phase = SESSION_WAITING;
            /* TODO: tell the client who won (winner id) + final standings. */
            break;
        default:
            /* session->admin types shouldn't arrive here; ignore. */
            break;
    }
}

/*
 * Push the whole game state to the client as an UPD_GAME request.
 *
 * ASSUMPTION (unconfirmed): the body is the raw GameState bytes. Both server
 * and client compile libcommon, so the layout matches on the same arch - but
 * confirm this serialization format with the client author before relying on
 * it. See htttp.md UPD_GAME.
 */
static void session_push_game(Session *s, session_t *sh) {
    htttp_request_t req;
    memset(&req, 0, sizeof req);
    snprintf(req.method, sizeof req.method, "UPD_GAME");
    snprintf(req.path,   sizeof req.path,   "/game/state");
    req.body     = (const uint8_t *)&s->game;
    req.body_len = (uint32_t)sizeof s->game;

    uint8_t out[SESSION_MAX_FRAME];
    uint32_t out_len = sizeof out;
    if (htttp_serialize_request(&req, out, &out_len) == HTTTP_OK)
        session_send(sh, out, out_len);
}

void session_main(int client_fd, int admin_fd) {
    Session s;
    session_reset(&s, client_fd, admin_fd);

    /* --- handshake (libtetrissh) --- */
    session_t sh;
    /* TODO: load the server's RSA private key (EVP_PKEY*) and cert path.
     * Paths come from .tetrishrc; load once with OpenSSL. */
    EVP_PKEY   *priv      = NULL;
    const char *cert_path = NULL;

    if (session_accept(&sh, client_fd, priv, cert_path) != SESSION_OK) {
        close(client_fd);
        return;
    }

    /* --- main loop ---
     * One poll() multiplexes three things: client htttp frames, admin messages,
     * and the gravity tick deadline. The poll timeout is "ms until the next
     * tick", so gravity fires on time while we still react to input/admin. */
    uint8_t buf[SESSION_MAX_FRAME];
    long next_tick = now_ms() + TICK_MS;

    while (true) {
        long timeout = next_tick - now_ms();
        if (timeout < 0) timeout = 0;

        struct pollfd pfds[2];
        pfds[0].fd = client_fd; pfds[0].events = POLLIN; pfds[0].revents = 0;
        pfds[1].fd = admin_fd;  pfds[1].events = POLLIN; pfds[1].revents = 0;

        int pr = poll(pfds, 2, (int)timeout);
        if (pr < 0) {
            if (errno == EINTR) continue;
            perror("poll");
            break;
        }

        /* (1) client htttp frame.
         * NOTE: session_recv blocks until a full frame is in (it handles short
         * reads internally). poll only tells us bytes are available, so a
         * fragmented frame could briefly stall the tick. Acceptable for now;
         * revisit if latency matters. */
        if (pfds[0].revents & POLLIN) {
            uint32_t len = sizeof buf;
            int rc = session_recv(&sh, buf, &len);
            if (rc == SESSION_OK) {
                htttp_request_t req;
                if (htttp_parse_request(buf, len, &req) == HTTTP_OK)
                    session_dispatch(&s, &req);
            } else if (rc == SESSION_ERR_IO || rc == SESSION_ERR_TOOBIG) {
                break;   /* client closed or stream desynced */
            }
            /* other recoverable errors: skip this frame, keep going */
        }
        if (pfds[0].revents & (POLLHUP | POLLERR))
            break;   /* client disconnected */

        /* (2) admin message (seed on start, garbage, room/owner updates) */
        if (pfds[1].revents & POLLIN) {
            AdminMsg m;
            if (admin_recv(admin_fd, &m) == 0)
                session_handle_admin(&s, &m);
            else
                break;   /* admin gone -> tetrisd is shutting down */
        }
        if (pfds[1].revents & (POLLHUP | POLLERR))
            break;

        /* (3) gravity tick, only while a game is running */
        if (now_ms() >= next_tick) {
            next_tick += TICK_MS;
            if (s.session.phase == SESSION_PLAYING) {
                tetrisbrain_tick(&s.game);
                session_push_game(&s, &sh);

                if (tetrisbrain_game_over(&s.game)) {
                    s.session.phase = SESSION_GAME_OVER;
                    /* report final score so the admin can rank the room */
                    AdminMsg go = { .type = ADMIN_GAMEOVER, .score = s.game.score };
                    admin_send(admin_fd, &go);
                }
            }
        }
    }

    session_close(&sh);
    close(client_fd);
    close(admin_fd);
}

/*
 * Entry point of the session binary. tetrisd execs it as:
 *     session <client_fd> <admin_fd>
 * where client_fd is the client socket and admin_fd is this session's end of
 * the socketpair to the admin thread.
 */
int main(int argc, char **argv) {
    if (argc < 3) {
        fprintf(stderr, "usage: %s <client_fd> <admin_fd>\n", argv[0]);
        return 1;
    }

    /* A dead client socket must not kill us with SIGPIPE on session_send. */
    signal(SIGPIPE, SIG_IGN);

    int client_fd = atoi(argv[1]);
    int admin_fd  = atoi(argv[2]);
    session_main(client_fd, admin_fd);
    return 0;
}
