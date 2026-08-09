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

#include <errno.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "libcommon/logmsg.h"

#include <openssl/pem.h>

#include "libcommon/rc.h"
#include "libhtttp/htttp.h"
#include "libtetrisauth/tetrisauth.h"
#include "libtetrisbrain/board.h" /* board_add_garbage */
#include "libtetrisbrain/tetrisbrain.h"
#include "libtetrissh/tetrissh.h"
#include "tetrisd/adminmsg.h"
#include "tetrisd/logpath.h"
#include "tetrisd/session.h"

/*
 * Load the server's RSA private key.
 *
 * Plain OpenSSL rather than libtetrissh's load_private_key(): that lives in
 * src/libtetrissh/common.h, which is deliberately NOT in include/ so the
 * OpenSSL helper surface stays private to that library. session_accept() takes
 * an EVP_PKEY* precisely so the application owns key loading.
 */
static EVP_PKEY *load_server_key(const char *path) {
  FILE *fp = fopen(path, "r");
  if (fp == NULL)
    return NULL;
  EVP_PKEY *key = PEM_read_PrivateKey(fp, NULL, NULL, NULL);
  fclose(fp);
  return key;
}

/* Gravity clock: the brain advances one tick per TICK_MS of real time. */
#define TICK_HZ 20
#define TICK_MS (1000 / TICK_HZ) /* 50 ms */

/* Monotonic millisecond clock (immune to wall-clock changes). */
static long now_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}

/* One AdminMsg to/from the admin thread over the socketpair. The pair is a
 * stream, so both directions go through the framing helpers in adminmsg.h.
 * Return 0 on success, -1 on error or a closed peer. */
static int admin_send(int admin_fd, const AdminMsg *m) {
  return adminmsg_write(admin_fd, m);
}
static int admin_recv(int admin_fd, AdminMsg *m) {
  return adminmsg_read(admin_fd, m) == 1 ? 0 : -1;
}

/* Fresh session: connected, but not in a room and not playing yet. */
static void session_reset(Session *s, int client_fd, int admin_fd) {
  s->client_fd = client_fd;
  s->admin_fd = admin_fd;
  s->session.phase = SESSION_IDLE;
  s->session.room_id = ROOM_NONE;
  s->session.player_id = 0;
  s->session.is_owner = false;

  /*
   * The board is only initialised once the room starts (START), so every
   * player in the room gets the same seed and piece sequence.
   *
   * The scoreboard, though, has to be cleared HERE. tetrisbrain_init
   * deliberately leaves standings alone - they are not the engine's data -
   * so nothing else would ever zero them, and s->game is uninitialised stack
   * until START. Without this, the first UPD_GAME after joining would ship
   * whatever bytes happened to be on the stack as opponents' names and
   * scores.
   */
  memset(&s->game, 0, sizeof s->game);
  s->game.my_player_id = -1; /* not in a room yet */
}

/* The room started: seed comes from the admin thread, shared by all players. */
static void session_start_game(Session *s, unsigned seed) {
  tetrisbrain_init(&s->game, seed);
  s->session.phase = SESSION_PLAYING;
  (void)log_send(LOG_INFO,
                 "operation=session_start_game phase=complete seed=%u status=0",
                 seed);
}

/*
 * Forward any attack the brain has banked, and clear it.
 *
 * The rules decide how much garbage a clear is worth (see garbage_earn in
 * action.c); this only carries it. Cleared only once the admin has taken it,
 * so a full socketpair delays an attack rather than losing it.
 */
static void session_flush_garbage(Session *s) {
  if (s->game.garbage_out <= 0)
    return;

  AdminMsg out = {.type = ADMIN_GARBAGE, .lines = s->game.garbage_out};
  if (admin_send(s->admin_fd, &out) == 0)
    s->game.garbage_out = 0;
}

/* Value of the request's first body byte as an int (0..255). Empty body -> 0.
 * Serves every single-byte argument: MOVE/ROTATE/DROP flags and JOIN room id.
 */
static int body_byte(const htttp_request_t *req) {
  if (!req->body || req->body_len < 1)
    return 0;
  return (unsigned char)req->body[0];
}

/*
 * Route one parsed request. Method names are from htttp.md; the argument
 * encoding (where dir/type/roomid live in the request) is left as TODO until
 * confirmed with the client author.
 */
static void session_dispatch(Session *s, const htttp_request_t *req) {
  const char *m = req->method;

  /* Guest -> account upgrade (LOGIN/REGISTER/GUEST after the pre-auth gate
   * already passed). See include/libtetrisauth/tetrisauth.h. */
  if (tauth_offer(req, &s->session))
    return;

  /* --- gameplay: only valid once a game is running --- */
  if (s->session.phase == SESSION_PLAYING) {
    if (strcmp(m, "MOVE") == 0) {
      int dir = body_byte(req); /* 0=left, 1=right */
      tetrisbrain_input(&s->game, dir ? MOVE_RIGHT : MOVE_LEFT);
      (void)log_send(LOG_INFO,
                     "operation=session_dispatch phase=complete method=MOVE "
                     "status=200");
      return;
    }
    if (strcmp(m, "ROTATE") == 0) {
      int dir = body_byte(req); /* 0=left, 1=right */
      tetrisbrain_input(&s->game, dir ? MOVE_ROT_RIGHT : MOVE_ROT_LEFT);
      (void)log_send(LOG_INFO,
                     "operation=session_dispatch phase=complete method=ROTATE "
                     "status=200");
      return;
    }
    if (strcmp(m, "DROP") == 0) {
      int type = body_byte(req); /* 0=soft, 1=hard */
      tetrisbrain_input(&s->game, type ? MOVE_HARD_DROP : MOVE_SOFT_DROP);
      session_flush_garbage(s); /* a drop can complete a clear */
      (void)log_send(LOG_INFO,
                     "operation=session_dispatch phase=complete method=DROP "
                     "status=200");
      return;
    }
    if (strcmp(m, "HOLD") == 0) {
      tetrisbrain_input(&s->game, HOLD); /* HOLD() takes no argument */
      (void)log_send(LOG_INFO,
                     "operation=session_dispatch phase=complete method=HOLD "
                     "status=200");
      return;
    }
  }

  /* --- room control: forwarded to the admin thread over the socketpair --- */
  if (strcmp(m, "JOIN") == 0) {
    /* htttp.md: roomid 0=new, >0=that room. One raw byte (0..255). */
    AdminMsg out = {.type = ADMIN_JOIN, .room_id = body_byte(req)};
    tauth_name(out.name, sizeof out.name);
    int rc = admin_send(s->admin_fd, &out);
    (void)log_send(rc == 0 ? LOG_INFO : LOG_ERROR,
                   "operation=session_dispatch phase=complete method=JOIN "
                   "status=%d",
                   rc);
    /* admin replies with ADMIN_SESSION; handled in the main loop. */
    return;
  }
  if (strcmp(m, "LEAVE") == 0) {
    AdminMsg out = {.type = ADMIN_LEAVE};
    int rc = admin_send(s->admin_fd, &out);
    (void)log_send(rc == 0 ? LOG_INFO : LOG_ERROR,
                   "operation=session_dispatch phase=complete method=LEAVE "
                   "status=%d",
                   rc);
    return;
  }
  if (strcmp(m, "START") == 0) {
    AdminMsg out = {.type = ADMIN_START};
    int rc = admin_send(s->admin_fd, &out);
    (void)log_send(rc == 0 ? LOG_INFO : LOG_ERROR,
                   "operation=session_dispatch phase=complete method=START "
                   "status=%d",
                   rc);
    /* admin replies with ADMIN_SEED -> session_start_game(s, seed). */
    return;
  }

  /* Unknown / not-valid-in-this-phase method.
   * Error responses are out of scope per htttp.md, so ignore for now. */
  (void)log_send(LOG_WARN,
                 "operation=session_dispatch phase=complete method=%s "
                 "status=400",
                 m);
}

/* Serialize and send one request to the client. Shared by every push. */
static int push_request(session_t *sh, const char *method, const char *path,
                        const void *body, uint32_t body_len) {
  htttp_request_t req;
  memset(&req, 0, sizeof req);
  snprintf(req.method, sizeof req.method, "%s", method);
  snprintf(req.path, sizeof req.path, "%s", path);
  req.body = (const uint8_t *)body;
  req.body_len = body_len;

  uint8_t out[SESSION_MAX_FRAME];
  uint32_t out_len = sizeof out;
  int rc = htttp_serialize_request(&req, out, &out_len);
  if (rc != HTTTP_OK) {
    (void)log_send(LOG_ERROR,
                   "operation=push_request phase=complete method=%s status=%d",
                   method, rc);
    return rc;
  }
  rc = session_send(sh, out, out_len);
  if (rc != SESSION_OK) {
    (void)log_send(LOG_ERROR,
                   "operation=push_request phase=complete method=%s status=%d",
                   method, rc);
    return rc;
  }
  (void)log_send(strcmp(method, "UPD_GAME") == 0 ? LOG_DEBUG : LOG_INFO,
                 "operation=push_request phase=complete method=%s status=0",
                 method);
  return SESSION_OK;
}

/*
 * Push the session state (phase, room, player id, owner flag) to the client.
 *
 * This is the client's ONLY source of truth about the lobby: JOIN, LEAVE and
 * START have no responses of their own, so this push IS their acknowledgement.
 * Without it a client cannot tell a successful join from a refused one, and a
 * non-owner is never told the game began.
 */
static int session_push_session(Session *s, session_t *sh) {
  return push_request(sh, "UPD_SESSION", "/session/state", &s->session,
                      (uint32_t)sizeof s->session);
}

/*
 * Tell the client a request was refused, as an htttp RESPONSE.
 *
 * Refusals are the one server->client message that is a response rather than a
 * pushed request: it answers a specific command the client just sent, and
 * htttp already defines the status codes for it (403 not the owner, 409 already
 * in a room, 503 server full). Previously every one of these paths just
 * returned silently, which is why a refused JOIN looked exactly like a
 * successful one.
 */
static int session_push_reject(session_t *sh, int status) {
  htttp_response_t res;
  memset(&res, 0, sizeof res);
  res.status = status;

  uint8_t out[SESSION_MAX_FRAME];
  uint32_t out_len = sizeof out;
  if (htttp_serialize_response(&res, out, &out_len) != HTTTP_OK)
    return SESSION_ERR_PROTO;
  return session_send(sh, out, out_len);
}

/* Defined below; the standings handler needs it to refresh a client whose own
 * game has ended and whose tick therefore no longer pushes anything. */
static int session_push_game(Session *s, session_t *sh);

/* Apply one message from the admin thread. */
static int session_handle_admin(Session *s, session_t *sh, const AdminMsg *m) {
  int rc = SESSION_OK;
  switch (m->type) {
  case ADMIN_SESSION:
    s->session = m->session; /* new phase / room / owner */
    /* Keep the board's copy in step: this is the only place our
     * player_id is ever assigned or cleared, and the renderer reads it
     * from the GameState to know which scoreboard row is ours. */
    s->game.my_player_id =
        (s->session.room_id == ROOM_NONE) ? -1 : s->session.player_id;
    rc = session_push_session(s, sh);
    break;
  case ADMIN_SEED:
    session_start_game(s, m->seed);
    /* Phase is now PLAYING; tell the client before the first UPD_GAME
     * so it can switch screens rather than infer from frame arrival. */
    rc = session_push_session(s, sh);
    break;
  case ADMIN_RECV_GARBAGE:
    /* Only mid-round: a late attack must not disturb a finished board
     * or one waiting to start. Pushed straight out so the player sees
     * the rows arrive rather than on the next tick.
     *
     * game_over is checked as well as the phase: the phase only flips
     * on the next tick, leaving a window in which a dead board would
     * still take a hit and shift under the GAME OVER banner. */
    if (s->session.phase == SESSION_PLAYING && !s->game.game_over) {
      if (!board_add_garbage(&s->game, m->lines))
        s->game.game_over = true;
      rc = session_push_game(s, sh);
    }
    break;
  case ADMIN_STANDINGS:
    /*
     * The room's scoreboard, assembled and ranked by the admin thread.
     *
     * Copied into the GameState rather than pushed to the client on
     * its own: the board is already going out ~20 times a second, so
     * the scoreboard rides along for free and arrives in step with the
     * frame it describes. A separate push would need its own method,
     * its own client-side decode, and could arrive out of order with
     * the board it belongs to.
     *
     * Clamped rather than trusted. Both sides compile the same header,
     * so a count above MAX_STANDINGS should be impossible - but this
     * value is about to index an array, and the cost of being sure is
     * one comparison.
     */
    {
      int n = m->standing_count;
      if (n < 0)
        n = 0;
      if (n > MAX_STANDINGS)
        n = MAX_STANDINGS;
      memcpy(s->game.standings, m->standings,
             (size_t)n * sizeof s->game.standings[0]);
      s->game.standing_count = n;

      /*
       * While we are playing, the next tick pushes the board anyway
       * and this rides along. Once we have topped out the tick stops
       * pushing - so without this, a dead player's scoreboard would
       * freeze at the instant they died, which is precisely when
       * they have nothing to do but watch the others finish.
       *
       * GAME_OVER specifically, NOT "anything but PLAYING". A frame
       * is the client's start signal - net.c promotes CLI_WAITING to
       * CLI_PLAYING on any UPD_GAME - so pushing one while merely
       * WAITING throws the player into the game screen on a board
       * that has never been initialised and is not being ticked.
       */
      if (s->session.phase == SESSION_GAME_OVER)
        rc = session_push_game(s, sh);
    }
    break;
  case ADMIN_RESULT:
    /* Room finished; m->winner = winning player_id. Back to the lobby.
     * The winner id rides in the body so the client can say who won
     * rather than only that the round ended. */
    s->session.phase = SESSION_WAITING;
    {
      int32_t winner = (int32_t)m->winner;
      rc = push_request(sh, "UPD_RESULT", "/game/result", &winner,
                        (uint32_t)sizeof winner);
    }
    if (rc == SESSION_OK)
      rc = session_push_session(s, sh);
    break;
  case ADMIN_REJECT:
    /* A command the admin thread refused. reason carries the htttp
     * status so the wire code and the log agree. */
    rc = session_push_reject(sh, m->reason);
    break;
  default:
    /* session->admin types shouldn't arrive here; ignore. */
    break;
  }
  return rc;
}

/*
 * Push the whole game state to the client as an UPD_GAME request.
 *
 * ASSUMPTION (unconfirmed): the body is the raw GameState bytes. Both server
 * and client compile libcommon, so the layout matches on the same arch - but
 * confirm this serialization format with the client author before relying on
 * it. See htttp.md UPD_GAME.
 */
static int session_push_game(Session *s, session_t *sh) {
  return push_request(sh, "UPD_GAME", "/game/state", &s->game,
                      (uint32_t)sizeof s->game);
}

void session_main(int client_fd, int admin_fd) {
  (void)log_send(LOG_INFO,
                 "operation=session_main event=started client_fd=%d "
                 "admin_fd=%d status=0",
                 client_fd, admin_fd);
  Session s;
  session_reset(&s, client_fd, admin_fd);

  /* --- handshake (libtetrissh) ---
   *
   * key_path and cert_path come from .tetrishrc, used as written: relative to
   * the project root, which is the working directory tetrisd is started from
   * and the one dspawn2 preserves. */
  char key_path[PATH_MAX], cert_path_buf[PATH_MAX];
  (void)rc_get("key_path", "auth/private_key.pem", key_path, sizeof key_path);
  (void)rc_get("cert_path", "auth/server_signed.crt", cert_path_buf,
               sizeof cert_path_buf);

  EVP_PKEY *priv = load_server_key(key_path);
  if (priv == NULL) {
    fprintf(stderr, "session: cannot load private key %s\n", key_path);
    (void)log_send(LOG_ERROR,
                   "operation=session_main phase=complete status=-1 "
                   "reason=private_key");
    close(client_fd);
    close(admin_fd);
    return;
  }

  session_t sh;
  int hs = session_accept(&sh, client_fd, priv, cert_path_buf);
  log_send(LOG_DEBUG, "player session handshake status=%d", hs);
  /* The key is only needed to sign the handshake nonce. Free it immediately
   * so a long-lived session is not sitting on private key material it can no
   * longer use. */
  EVP_PKEY_free(priv);

  if (hs != SESSION_OK) {
    log_level_t level =
        hs == SESSION_ERR_CRYPTO ? LOG_ERROR
        : hs == SESSION_ERR_AUTH || hs == SESSION_ERR_PROTO ||
                hs == SESSION_ERR_TOOBIG
            ? LOG_WARN
            : LOG_INFO;
    (void)log_send(level,
                   "operation=session_main phase=complete status=%d "
                   "reason=handshake",
                   hs);
    close(client_fd);
    close(admin_fd);
    return;
  }

  /* Pre-auth gate: owns sh until the client is an account or an accepted
   * guest. Must run before the poll loop starts - see
   * include/libtetrisauth/tetrisauth.h ("THE SEAM"). */
  if (tauth_login(&sh) != TAUTH_OK) {
    session_close(&sh);
    close(client_fd);
    close(admin_fd);
    return;
  }
  (void)log_send(LOG_INFO,
                 "operation=session_main event=authenticated client_fd=%d "
                 "status=0",
                 client_fd);

  /* --- main loop ---
   * One poll() multiplexes three things: client htttp frames, admin messages,
   * and the gravity tick deadline. The poll timeout is "ms until the next
   * tick", so gravity fires on time while we still react to input/admin. */
  uint8_t buf[SESSION_MAX_FRAME];
  long next_tick = now_ms() + TICK_MS;

  /* Last figures reported to the admin, so ADMIN_SCORE is sent on change
   * rather than on every tick. Start at -1 so the first real value (0 at the
   * start of a round) still counts as a change and seeds everyone's board. */
  int last_score = -1, last_lines = -1;

  while (true) {
    long timeout = next_tick - now_ms();
    if (timeout < 0)
      timeout = 0;

    struct pollfd pfds[2];
    pfds[0].fd = client_fd;
    pfds[0].events = POLLIN;
    pfds[0].revents = 0;
    pfds[1].fd = admin_fd;
    pfds[1].events = POLLIN;
    pfds[1].revents = 0;

    int pr = poll(pfds, 2, (int)timeout);
    if (pr < 0) {
      if (errno == EINTR)
        continue;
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
        break; /* client closed or stream desynced */
      }
      /* other recoverable errors: skip this frame, keep going */
    }
    if (pfds[0].revents & (POLLHUP | POLLERR))
      break; /* client disconnected */

    /* (2) admin message (seed on start, garbage, room/owner updates) */
    if (pfds[1].revents & POLLIN) {
      AdminMsg m;
      if (admin_recv(admin_fd, &m) == 0) {
        if (session_handle_admin(&s, &sh, &m) != SESSION_OK)
          break; /* write failure, including EPIPE: tear the session down */
      }
      else
        break; /* admin gone -> tetrisd is shutting down */
    }
    if (pfds[1].revents & (POLLHUP | POLLERR))
      break;

    /* (3) gravity tick, only while a game is running */
    if (now_ms() >= next_tick) {
      next_tick += TICK_MS;
      if (s.session.phase == SESSION_PLAYING) {
        tetrisbrain_tick(&s.game);
        session_flush_garbage(&s); /* gravity can complete a clear */

        /*
         * Tell the admin when our figures move, so it can republish
         * the room's scoreboard and everyone can watch this player's
         * progress.
         *
         * Only on an actual change. Score and lines both move solely
         * on a line clear, so this is a handful of messages per round
         * rather than one per tick - the difference between a quiet
         * socketpair and 20 fan-out broadcasts a second per player.
         */
        if (s.game.score != last_score || s.game.lines != last_lines) {
          last_score = s.game.score;
          last_lines = s.game.lines;
          AdminMsg sc = {.type = ADMIN_SCORE,
                         .score = s.game.score,
                         .lines = s.game.lines};
          admin_send(admin_fd, &sc);
        }

        if (session_push_game(&s, &sh) != SESSION_OK)
          break; /* dead/closed client detected by write() */

        if (tetrisbrain_game_over(&s.game)) {
          s.session.phase = SESSION_GAME_OVER;
          /* report final score so the admin can rank the room */
          AdminMsg go = {.type = ADMIN_GAMEOVER, .score = s.game.score};
          admin_send(admin_fd, &go);
        }
      }
    }
  }

  session_close(&sh);
  close(client_fd);
  close(admin_fd);
  (void)log_send(LOG_INFO,
                 "operation=session_main phase=complete status=0");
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

  (void)log_open_configured();
  atexit(log_close);

  int client_fd = atoi(argv[1]);
  int admin_fd = atoi(argv[2]);
  session_main(client_fd, admin_fd);
  return 0;
}
