/*
 * room.c - room table + message routing (admin thread only, no locks).
 *
 * Each Room keeps the list of its members (their session fds), so broadcasts
 * and garbage routing iterate the room's own members instead of scanning every
 * client. A client's room_id/player_id/owner flag live in its SessionState;
 * join/leave keep the two views in sync.
 *
 * Author: Phatsakorn Ukanchanakitti
 */

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "tetrisd/tetrisd.h"   /* MAX_SESSIONS / MAX_ROOMS / MAX_ROOM_MEMBERS */
#include "tetrisd/room.h"

/* Admin-side record of one connected session. */
typedef struct {
    int          fd;      /* socketpair to the session; -1 = free slot */
    pid_t        pid;
    SessionState state;   /* phase, room_id, player_id, is_owner       */
    int          score;   /* final score, reported on ADMIN_GAMEOVER   */
} Client;

/* One active room, owning the list of its members. */
typedef struct {
    int          id;                        /* room number; 0 = free slot   */
    SessionPhase phase;                     /* WAITING, then PLAYING         */
    unsigned     seed;                      /* shared piece-stream seed      */
    int          next_player_id;            /* ids handed out in join order  */
    int          members[MAX_ROOM_MEMBERS]; /* member session fds            */
    int          count;                     /* number of members             */
} Room;

static Client g_clients[MAX_SESSIONS];
static Room   g_rooms[MAX_ROOMS];
static bool   g_inited = false;
static bool   g_seeded = false;

/* ---- setup -------------------------------------------------------------- */

static void ensure_init(void) {
    if (g_inited) return;
    for (int i = 0; i < MAX_SESSIONS; i++) g_clients[i].fd = -1;  /* 0 is a valid fd */
    for (int i = 0; i < MAX_ROOMS; i++)  { g_rooms[i].id = 0; g_rooms[i].count = 0; }
    g_inited = true;
}

/* Fresh, well-distributed 32-bit seed. Seeded once from time + pid so every
 * server run - and every game - gets a different stream. */
static unsigned gen_seed(void) {
    if (!g_seeded) {
        srand((unsigned)time(NULL) ^ (unsigned)getpid());
        g_seeded = true;
    }
    /* rand() yields only 15-31 bits; combine calls for a full 32-bit value. */
    return ((unsigned)rand() << 17) ^ ((unsigned)rand() << 2) ^ (unsigned)rand();
}

/* ---- lookups ------------------------------------------------------------ */

static Client *client_find(int fd) {
    for (int i = 0; i < MAX_SESSIONS; i++)
        if (g_clients[i].fd == fd) return &g_clients[i];
    return NULL;
}

static Client *client_alloc(int fd, pid_t pid) {
    for (int i = 0; i < MAX_SESSIONS; i++) {
        if (g_clients[i].fd < 0) {
            Client *c = &g_clients[i];
            c->fd = fd;
            c->pid = pid;
            c->state.phase     = SESSION_IDLE;
            c->state.room_id   = ROOM_NONE;
            c->state.player_id = 0;
            c->state.is_owner  = false;
            /* Slots are recycled, so a fresh client would otherwise inherit
             * the previous occupant's final score and could win a round it
             * never played. */
            c->score           = 0;
            return c;
        }
    }
    return NULL;   /* table full */
}

static Room *room_find(int id) {
    if (id <= 0) return NULL;
    for (int i = 0; i < MAX_ROOMS; i++)
        if (g_rooms[i].id == id) return &g_rooms[i];
    return NULL;
}

/* Create a room. id > 0 uses that number; id == 0 picks the smallest free one. */
static Room *room_create(int id) {
    if (id == 0) {
        for (int cand = 1; ; cand++)
            if (!room_find(cand)) { id = cand; break; }
    }
    for (int i = 0; i < MAX_ROOMS; i++) {
        if (g_rooms[i].id == 0) {
            Room *r = &g_rooms[i];
            r->id             = id;
            r->phase          = SESSION_WAITING;
            r->seed           = 0;
            r->next_player_id = 0;
            r->count          = 0;
            return r;
        }
    }
    return NULL;   /* room table full */
}

/* ---- room membership ---------------------------------------------------- */

static bool room_add_member(Room *r, int fd) {
    if (r->count >= MAX_ROOM_MEMBERS) return false;   /* room full */
    r->members[r->count++] = fd;
    return true;
}

static void room_del_member(Room *r, int fd) {
    for (int i = 0; i < r->count; i++) {
        if (r->members[i] == fd) {
            r->members[i] = r->members[--(r->count)];   /* swap-remove */
            return;
        }
    }
}

/* ---- sending ------------------------------------------------------------ */

static void send_msg(int fd, const AdminMsg *m) {
    /* Best-effort: a dead peer is cleaned up via client_close when the admin
     * thread sees its socketpair hang up. */
    (void)adminmsg_write(fd, m);
}

/* Push a session its current SessionState (phase / room / owner). */
static void send_session(const Client *c) {
    AdminMsg m;
    memset(&m, 0, sizeof m);
    m.type    = ADMIN_SESSION;
    m.session = c->state;
    send_msg(c->fd, &m);
}

/*
 * Tell one client its command was refused.
 *
 * Every rejection path below used to be a bare `return`. Combined with the
 * (then missing) UPD_SESSION push, that made a refused JOIN look exactly like a
 * successful one from the client's side - it sent a command and heard nothing
 * either way. `reason` is an htttp status; the session forwards it verbatim.
 */
static void send_reject(const Client *c, int reason) {
    AdminMsg m;
    memset(&m, 0, sizeof m);
    m.type   = ADMIN_REJECT;
    m.reason = reason;
    send_msg(c->fd, &m);
}

static void room_broadcast(const Room *r, const AdminMsg *m) {
    for (int i = 0; i < r->count; i++)
        send_msg(r->members[i], m);
}

/* ---- operation handlers ------------------------------------------------- */

/* Defined below with the game-over logic it belongs to; declared here because
 * the leave paths above the definition have to run it too. */
static void room_check_round_end(Room *r);

/* JOIN(room_id): 0 = create a new room, >0 = join that room (creating it if it
 * does not exist yet). First member of a room becomes its owner. */
static void handle_join(Client *c, const AdminMsg *msg) {
    if (c->state.room_id != ROOM_NONE) {         /* already in a room */
        send_reject(c, REJECT_CONFLICT);
        return;
    }

    int want = msg->room_id;
    Room *r = (want == 0) ? NULL : room_find(want);

    /*
     * Refuse to join a round already in progress.
     *
     * ADMIN_SEED was broadcast when that round started, so a late joiner never
     * receives it: it would sit in SESSION_WAITING with no board while the
     * others played, unable to do anything until the round ended. Rejecting is
     * honest; silently admitting them was not.
     */
    if (r && r->phase == SESSION_PLAYING) {
        send_reject(c, REJECT_CONFLICT);
        return;
    }

    if (!r) r = room_create(want);
    if (!r) {                                    /* room table full */
        send_reject(c, REJECT_FULL);
        return;
    }
    if (!room_add_member(r, c->fd)) {             /* room full */
        send_reject(c, REJECT_FULL);
        return;
    }

    c->state.room_id   = r->id;
    c->state.player_id = r->next_player_id++;
    c->state.is_owner  = (r->count == 1);        /* first member = owner */
    c->state.phase     = SESSION_WAITING;

    send_session(c);
}

static void handle_leave(Client *c) {
    int  room_id   = c->state.room_id;
    bool was_owner = c->state.is_owner;
    if (room_id == ROOM_NONE) { send_session(c); return; }

    Room *r = room_find(room_id);
    if (r) room_del_member(r, c->fd);

    c->state.room_id   = ROOM_NONE;
    c->state.player_id = 0;
    c->state.is_owner  = false;
    c->state.phase     = SESSION_IDLE;
    c->score           = 0;         /* not this room's business any more */
    send_session(c);                             /* now idle */

    if (r) {
        if (r->count == 0) {
            r->id = 0;                           /* free the empty room */
        } else {
            if (was_owner) {                     /* promote a new owner */
                Client *o = client_find(r->members[0]);
                if (o) { o->state.is_owner = true; send_session(o); }
            }
            /* Walking out mid-round can be what ends it: everyone left behind
             * may already have topped out. */
            room_check_round_end(r);
        }
    }
}

/* START: owner only. Roll a fresh seed and hand the SAME seed to every member
 * so all boards generate the identical piece stream. */
static void handle_start(Client *c) {
    if (c->state.room_id == ROOM_NONE) {         /* not in a room */
        send_reject(c, REJECT_CONFLICT);
        return;
    }
    if (!c->state.is_owner) {                    /* only the owner may start */
        send_reject(c, REJECT_NOT_OWNER);
        return;
    }

    Room *r = room_find(c->state.room_id);
    if (!r || r->phase == SESSION_PLAYING) {     /* already running */
        send_reject(c, REJECT_CONFLICT);
        return;
    }

    r->seed  = gen_seed();
    r->phase = SESSION_PLAYING;

    for (int i = 0; i < r->count; i++) {         /* admin's own view */
        Client *m = client_find(r->members[i]);
        if (m) m->state.phase = SESSION_PLAYING;
    }

    AdminMsg m;                                  /* broadcast the shared seed */
    memset(&m, 0, sizeof m);
    m.type = ADMIN_SEED;
    m.seed = r->seed;
    room_broadcast(r, &m);
}

/* GARBAGE(lines): forward as RECV_GARBAGE to every other member of the room. */
static void handle_garbage(Client *c, const AdminMsg *msg) {
    if (c->state.room_id == ROOM_NONE) return;
    if (msg->lines <= 0)               return;

    Room *r = room_find(c->state.room_id);
    if (!r) return;

    AdminMsg out;
    memset(&out, 0, sizeof out);
    out.type  = ADMIN_RECV_GARBAGE;
    out.lines = msg->lines;

    for (int i = 0; i < r->count; i++)
        if (r->members[i] != c->fd)              /* everyone but the sender */
            send_msg(r->members[i], &out);
}

/*
 * Has this round finished? If so, announce the result and reset the room.
 *
 * "Finished" means every REMAINING member has topped out - so this must be
 * re-checked whenever the membership shrinks, not only when a player reports a
 * game over. A player who leaves or drops mid-round is the last one still
 * playing as far as this test is concerned; without the re-check the members
 * who already topped out sat in SESSION_GAME_OVER forever, waiting for a result
 * that could no longer arrive. That is the "a round can stop ending" bug: the
 * board stops updating (the session only pushes UPD_GAME while PLAYING) and no
 * UPD_RESULT ever follows.
 *
 * The room phase guard keeps it honest: a room in WAITING has no round to end,
 * so a departure from the lobby announces nothing.
 */
static void room_check_round_end(Room *r) {
    if (!r || r->phase != SESSION_PLAYING) return;
    if (r->count == 0)                     return;   /* nobody left to tell */

    /* still someone playing? then the room is not over yet. */
    for (int i = 0; i < r->count; i++) {
        Client *m = client_find(r->members[i]);
        if (m && m->state.phase != SESSION_GAME_OVER)
            return;
    }

    /* everyone finished -> highest score wins */
    int winner = -1, best = -1;
    for (int i = 0; i < r->count; i++) {
        Client *m = client_find(r->members[i]);
        if (m && (m->score > best ||
                  (m->score == best && m->state.player_id < winner))) {
            best   = m->score;
            winner = m->state.player_id;
        }
    }
    /*
     * Tie-break on the lowest player_id, which is join order.
     *
     * `>` alone made the winner depend on the order members happen to sit in
     * r->members[], which room_del_member reshuffles - so two identical games
     * could name different winners. Join order is arbitrary but stable and
     * explainable ("first to join wins a tie").
     */

    AdminMsg res;                          /* announce the result */
    memset(&res, 0, sizeof res);
    res.type   = ADMIN_RESULT;
    res.winner = winner;
    room_broadcast(r, &res);
    /* TODO: also send the full leaderboard (every player_id + final score,
     * ranked) to all members so each client can display final standings, not
     * just the winner. Needs a leaderboard payload in AdminMsg / a new msg. */

    /* reset the room so the owner can START another round */
    r->phase = SESSION_WAITING;
    for (int i = 0; i < r->count; i++) {
        Client *m = client_find(r->members[i]);
        if (m) {
            m->state.phase = SESSION_WAITING;
            m->score       = 0;   /* stale scores must not decide the next round */
        }
    }
}

/* GAMEOVER: a player topped out and reported its final score. The room is only
 * "over" once EVERY member has finished; the highest score then wins (this is a
 * score race, not last-survivor). */
static void handle_gameover(Client *c, const AdminMsg *msg) {
    if (c->state.room_id == ROOM_NONE) return;

    c->state.phase = SESSION_GAME_OVER;
    c->score       = msg->score;          /* remember the reported score */

    room_check_round_end(room_find(c->state.room_id));
}

/* ---- public API --------------------------------------------------------- */

void client_add(int fd, pid_t pid) {
    ensure_init();
    if (client_alloc(fd, pid) != NULL)   /* starts IDLE; the session knows */
        return;

    /*
     * Session table full.
     *
     * This used to be a bare drop, and it was the worst kind: the session had
     * completed its handshake and looked connected, but was invisible to
     * client_handle, so every command it ever sent was silently ignored. The
     * player saw a lobby that never responded.
     *
     * Written straight to the fd rather than through send_reject(), which
     * needs a Client we could not allocate - that is the whole problem here.
     */
    AdminMsg m;
    memset(&m, 0, sizeof m);
    m.type   = ADMIN_REJECT;
    m.reason = REJECT_FULL;
    send_msg(fd, &m);
}

void client_handle(int fd, const AdminMsg *msg) {
    Client *c = client_find(fd);
    if (!c) return;

    switch (msg->type) {
        case ADMIN_JOIN:     handle_join(c, msg);    break;
        case ADMIN_LEAVE:    handle_leave(c);        break;
        case ADMIN_START:    handle_start(c);        break;
        case ADMIN_GARBAGE:  handle_garbage(c, msg); break;
        case ADMIN_GAMEOVER: handle_gameover(c, msg); break;
        default: break;   /* admin->session types shouldn't arrive here */
    }
}

void client_close(int fd) {
    Client *c = client_find(fd);
    if (!c) return;

    int  room_id   = c->state.room_id;
    bool was_owner = c->state.is_owner;

    if (room_id != ROOM_NONE) {
        Room *r = room_find(room_id);
        if (r) {
            room_del_member(r, fd);
            if (r->count == 0) {
                r->id = 0;                       /* free the empty room */
            } else {
                if (was_owner) {                 /* promote a new owner */
                    Client *o = client_find(r->members[0]);
                    if (o) { o->state.is_owner = true; send_session(o); }
                }
                /* A player who drops mid-round is gone for good: it has just
                 * been taken out of r->members, so if everyone still in the
                 * room has topped out, this is what ends the round. */
                room_check_round_end(r);
            }
        }
    }

    c->fd = -1;   /* free the slot (admin thread closes the fd) */
}
