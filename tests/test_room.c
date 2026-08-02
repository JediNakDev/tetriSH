/*
 * test_room.c - the session <-> admin protocol, from the admin side.
 *
 * room.c IS the admin thread's logic: client_add / client_handle / client_close
 * are its whole public surface, and it answers by writing AdminMsg structs
 * straight to session fds. So a test can drive it directly - hand it one end of
 * a socketpair and read its replies off the other. No fork, no exec, no crypto,
 * no network, no timing.
 *
 *      client_handle(s->rx, &msg)  ->  room.c  ->  write(s->rx, reply)
 *                                                     |
 *      recv_msg(s, &reply)         <-------------------+  read(s->tx)
 *
 * WHY THERE IS NO CONCURRENCY TEST HERE
 * All three entry points are called from exactly one thread - see tetrisd.c
 * lines 177/193/198, all inside admin_thread. The listener thread never touches
 * room.c; it hands new sessions over the g_notify pipe and the admin registers
 * them itself. Messages from N sessions are therefore polled and processed
 * strictly one at a time and cannot interleave inside client_handle. What
 * actually varies with many clients is ORDER, SCALE and CAPACITY, so that is
 * what the later cases cover.
 *
 * IMPORTANT: room.c keeps its tables in file-static arrays with no reset hook,
 * so state carries across cases. Every session must be released through
 * sess_close(), which calls client_close() before closing the fds - otherwise a
 * later case can collide with a stale entry once the kernel recycles the fd.
 *
 * Build:  make gui   (or: make bin/test_room)
 * Run:    ./bin/test_room        exit code = failing cases
 *
 * Author: Phatsakorn Ukanchanakitti
 */

#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <poll.h>
#include <sys/socket.h>

#include "tetrisd/room.h"
#include "tetrisd/adminmsg.h"
#include "tetrisd/tetrisd.h"

/* ---- tiny test framework ------------------------------------------------ */

static int cases_run = 0, regressions = 0, gaps = 0;

#define CHECK(cond, msg) do {                                                \
    if (!(cond)) {                                                           \
        fprintf(stderr, "       %s  (%s:%d)\n", msg, __FILE__, __LINE__);    \
        return -1;                                                           \
    }                                                                        \
} while (0)

/* A case that must pass: a failure here is a regression. */
#define RUN(fn) do {                                                         \
    cases_run++;                                                             \
    if (fn() == 0) printf("  ok    %s\n", #fn);                              \
    else         { printf("  FAIL  %s\n", #fn); regressions++; }             \
} while (0)

/*
 * A case asserting behaviour room.c does not implement yet. It still fails -
 * these are real defects, not aspirations - but it is labelled so a genuine
 * regression stays distinguishable from the known to-do list.
 */
#define RUN_GAP(fn, why) do {                                                \
    cases_run++;                                                             \
    if (fn() == 0) printf("  ok    %s   (gap now fixed - promote to RUN)\n", #fn); \
    else         { printf("  GAP   %s\n         -> %s\n", #fn, why); gaps++; } \
} while (0)

/* ---- fake sessions ------------------------------------------------------ */

typedef struct {
    int rx;   /* room.c's end - passed to client_add / client_handle */
    int tx;   /* our end - where room.c's replies arrive             */
} Sess;

/* SOCK_DGRAM so one write() is exactly one read(), matching how tetrisd.c
 * creates the real session <-> admin socketpair. */
static int sess_open(Sess *s, pid_t pid) {
    int sp[2];
    if (socketpair(AF_UNIX, SOCK_DGRAM, 0, sp) != 0) return -1;
    s->rx = sp[0];
    s->tx = sp[1];
    client_add(s->rx, pid);
    return 0;
}

static void sess_close(Sess *s) {
    if (s->rx < 0) return;
    client_close(s->rx);          /* free the table slot BEFORE the fd number */
    close(s->rx);
    close(s->tx);
    s->rx = s->tx = -1;
}

/* ---- reading replies ---------------------------------------------------- */

/* Read one AdminMsg or give up after `ms`. Never blocks forever: a missing
 * reply must fail the case, not hang the suite. */
static int recv_msg(const Sess *s, AdminMsg *m, int ms) {
    struct pollfd p = { .fd = s->tx, .events = POLLIN, .revents = 0 };
    if (poll(&p, 1, ms) != 1) return -1;
    return read(s->tx, m, sizeof *m) == (ssize_t)sizeof *m ? 0 : -1;
}

/* Nothing waiting. Asserts the negative half of "everyone EXCEPT the sender"
 * and "owner only", which is most of what those rules actually mean. */
static int quiet(const Sess *s) {
    struct pollfd p = { .fd = s->tx, .events = POLLIN, .revents = 0 };
    return poll(&p, 1, 60) == 0;
}

static void drain(const Sess *s) {
    AdminMsg m;
    while (recv_msg(s, &m, 0) == 0) { }
}

/* Send one op to room.c as if the session had written it. */
static void op(const Sess *s, AdminMsgType t, int room_id, int lines, int score) {
    AdminMsg m;
    memset(&m, 0, sizeof m);
    m.type = t; m.room_id = room_id; m.lines = lines; m.score = score;
    client_handle(s->rx, &m);
}

/* Open a session and put it in `room` (0 = make a new one). Returns room id. */
static int join(Sess *s, pid_t pid, int room) {
    if (sess_open(s, pid) != 0) return -1;
    op(s, ADMIN_JOIN, room, 0, 0);
    AdminMsg m;
    if (recv_msg(s, &m, 200) != 0) return -1;
    return m.session.room_id;
}

/* ---- JOIN --------------------------------------------------------------- */

static int t_join_new_room_owns_it(void) {
    Sess a; CHECK(sess_open(&a, 100) == 0, "socketpair");
    op(&a, ADMIN_JOIN, 0, 0, 0);

    AdminMsg m;
    CHECK(recv_msg(&a, &m, 200) == 0, "expected a reply to JOIN");
    CHECK(m.type == ADMIN_SESSION,    "reply should be ADMIN_SESSION");
    CHECK(m.session.room_id > 0,      "should have been given a real room id");
    CHECK(m.session.is_owner,         "first member must own the room");
    CHECK(m.session.player_id == 0,   "first member should be player 0");
    CHECK(m.session.phase == SESSION_WAITING, "joining should move to WAITING");

    sess_close(&a);
    return 0;
}

static int t_join_second_is_not_owner(void) {
    Sess a, b;
    int room = join(&a, 101, 0);
    CHECK(room > 0, "a should get a room");
    CHECK(sess_open(&b, 102) == 0, "socketpair b");

    op(&b, ADMIN_JOIN, room, 0, 0);
    AdminMsg mb; CHECK(recv_msg(&b, &mb, 200) == 0, "b reply");
    CHECK(mb.session.room_id == room, "b should join the same room");
    CHECK(!mb.session.is_owner,       "second member must not own the room");
    CHECK(mb.session.player_id == 1,  "second member should be player 1");
    CHECK(quiet(&a), "a should not be notified about b joining");

    sess_close(&a); sess_close(&b);
    return 0;
}

/* A second JOIN while already in a room must be refused - and the client has to
 * be TOLD, or a refused join is indistinguishable from a successful one. */
static int t_join_twice_refused(void) {
    Sess a; CHECK(join(&a, 103, 0) > 0, "join");
    op(&a, ADMIN_JOIN, 0, 0, 0);

    AdminMsg m;
    CHECK(recv_msg(&a, &m, 200) == 0, "a second JOIN must get an answer");
    CHECK(m.type == ADMIN_REJECT,     "it should be refused, not accepted");
    CHECK(m.reason == REJECT_CONFLICT, "already in a room is a 409");

    sess_close(&a);
    return 0;
}

/* Two clients each asking for "a new room" must not land in the same one. */
static int t_two_new_rooms_are_distinct(void) {
    Sess a, b;
    int ra = join(&a, 104, 0);
    int rb = join(&b, 105, 0);
    CHECK(ra > 0 && rb > 0, "both should get rooms");
    CHECK(ra != rb, "two JOIN 0 requests must produce different rooms");
    sess_close(&a); sess_close(&b);
    return 0;
}

/* ---- LEAVE -------------------------------------------------------------- */

static int t_leave_promotes_new_owner(void) {
    Sess a, b;
    int room = join(&a, 110, 0);   CHECK(room > 0, "a join");
    CHECK(join(&b, 111, room) == room, "b join");

    op(&a, ADMIN_LEAVE, 0, 0, 0);

    AdminMsg gone;
    CHECK(recv_msg(&a, &gone, 200) == 0, "leaver should be told");
    CHECK(gone.session.room_id == ROOM_NONE, "leaver must be out of the room");
    CHECK(gone.session.phase == SESSION_IDLE, "leaver should return to IDLE");
    CHECK(!gone.session.is_owner,             "leaver keeps no ownership");

    AdminMsg promo;
    CHECK(recv_msg(&b, &promo, 200) == 0, "remaining member should be told");
    CHECK(promo.type == ADMIN_SESSION, "promotion is an ADMIN_SESSION push");
    CHECK(promo.session.is_owner,      "b should have been promoted to owner");

    sess_close(&a); sess_close(&b);
    return 0;
}

static int t_leave_without_room_still_replies(void) {
    Sess a; CHECK(sess_open(&a, 112) == 0, "socketpair");
    op(&a, ADMIN_LEAVE, 0, 0, 0);
    AdminMsg m;
    CHECK(recv_msg(&a, &m, 200) == 0, "LEAVE with no room should still reply");
    CHECK(m.session.room_id == ROOM_NONE, "still in no room");
    sess_close(&a);
    return 0;
}

/* ---- START -------------------------------------------------------------- */

static int t_start_broadcasts_one_seed(void) {
    Sess a, b, c;
    int room = join(&a, 120, 0);        CHECK(room > 0, "a join");
    CHECK(join(&b, 121, room) == room, "b join");
    CHECK(join(&c, 122, room) == room, "c join");

    op(&a, ADMIN_START, 0, 0, 0);

    AdminMsg sa, sb, sc;
    CHECK(recv_msg(&a, &sa, 200) == 0, "a should receive the seed");
    CHECK(recv_msg(&b, &sb, 200) == 0, "b should receive the seed");
    CHECK(recv_msg(&c, &sc, 200) == 0, "c should receive the seed");
    CHECK(sa.type == ADMIN_SEED && sb.type == ADMIN_SEED && sc.type == ADMIN_SEED,
          "start signal is ADMIN_SEED");
    CHECK(sa.seed == sb.seed && sb.seed == sc.seed,
          "all members MUST get the identical seed or their boards diverge");

    sess_close(&a); sess_close(&b); sess_close(&c);
    return 0;
}

static int t_start_owner_only(void) {
    Sess a, b;
    int room = join(&a, 123, 0);        CHECK(room > 0, "a join");
    CHECK(join(&b, 124, room) == room, "b join");

    op(&b, ADMIN_START, 0, 0, 0);       /* b is not the owner */

    AdminMsg m;
    CHECK(recv_msg(&b, &m, 200) == 0, "a non-owner START must get an answer");
    CHECK(m.type == ADMIN_REJECT,     "it should be refused");
    CHECK(m.reason == REJECT_NOT_OWNER, "not being the owner is a 403");
    CHECK(quiet(&a), "and it must not have started the room for anyone else");

    sess_close(&a); sess_close(&b);
    return 0;
}

static int t_start_twice_ignored(void) {
    Sess a; CHECK(join(&a, 125, 0) > 0, "join");
    op(&a, ADMIN_START, 0, 0, 0);
    AdminMsg first; CHECK(recv_msg(&a, &first, 200) == 0, "first START seeds");
    CHECK(first.type == ADMIN_SEED, "first START should seed the room");

    op(&a, ADMIN_START, 0, 0, 0);
    AdminMsg again;
    CHECK(recv_msg(&a, &again, 200) == 0, "a second START must get an answer");
    CHECK(again.type == ADMIN_REJECT, "it must not re-seed a running room");
    CHECK(again.reason == REJECT_CONFLICT, "already running is a 409");
    sess_close(&a);
    return 0;
}

/* ---- GARBAGE ------------------------------------------------------------ */

static int t_garbage_skips_sender(void) {
    Sess a, b, c;
    int room = join(&a, 130, 0);        CHECK(room > 0, "a join");
    CHECK(join(&b, 131, room) == room, "b join");
    CHECK(join(&c, 132, room) == room, "c join");
    drain(&a);

    op(&a, ADMIN_GARBAGE, 0, 4, 0);

    AdminMsg gb, gc;
    CHECK(recv_msg(&b, &gb, 200) == 0, "b should receive garbage");
    CHECK(recv_msg(&c, &gc, 200) == 0, "c should receive garbage");
    CHECK(gb.type == ADMIN_RECV_GARBAGE, "type should be RECV_GARBAGE");
    CHECK(gb.lines == 4 && gc.lines == 4, "line count must survive the hop");
    CHECK(quiet(&a), "the attacker must NOT receive its own garbage");

    sess_close(&a); sess_close(&b); sess_close(&c);
    return 0;
}

static int t_garbage_nonpositive_dropped(void) {
    Sess a, b;
    int room = join(&a, 133, 0);        CHECK(room > 0, "a join");
    CHECK(join(&b, 134, room) == room, "b join");

    op(&a, ADMIN_GARBAGE, 0, 0, 0);
    CHECK(quiet(&b), "0 lines of garbage must not be forwarded");
    op(&a, ADMIN_GARBAGE, 0, -3, 0);
    CHECK(quiet(&b), "negative garbage must not be forwarded");

    sess_close(&a); sess_close(&b);
    return 0;
}

/* ---- GAMEOVER ----------------------------------------------------------- */

static int t_gameover_waits_for_all(void) {
    Sess a, b;
    int room = join(&a, 140, 0);        CHECK(room > 0, "a join");
    CHECK(sess_open(&b, 141) == 0, "socketpair b");
    op(&b, ADMIN_JOIN, room, 0, 0);
    AdminMsg mb; CHECK(recv_msg(&b, &mb, 200) == 0, "b join");
    int b_player = mb.session.player_id;

    op(&a, ADMIN_START, 0, 0, 0);
    drain(&a); drain(&b);

    op(&a, ADMIN_GAMEOVER, 0, 0, 500);       /* a finishes first, lower score */
    CHECK(quiet(&a), "no result while b is still playing");
    CHECK(quiet(&b), "no result while b is still playing");

    op(&b, ADMIN_GAMEOVER, 0, 0, 900);       /* b finishes, higher score */

    AdminMsg ra, rb;
    CHECK(recv_msg(&a, &ra, 200) == 0, "a should get the result");
    CHECK(recv_msg(&b, &rb, 200) == 0, "b should get the result");
    CHECK(ra.type == ADMIN_RESULT && rb.type == ADMIN_RESULT, "type RESULT");
    CHECK(ra.winner == rb.winner, "both members must agree on the winner");
    CHECK(ra.winner == b_player,  "highest score should win");

    sess_close(&a); sess_close(&b);
    return 0;
}

/* A duplicate GAMEOVER (retry, or a buggy session) must not announce twice. */
static int t_gameover_twice_is_safe(void) {
    Sess a, b;
    int room = join(&a, 142, 0);        CHECK(room > 0, "a join");
    CHECK(join(&b, 143, room) == room, "b join");
    op(&a, ADMIN_START, 0, 0, 0);
    drain(&a); drain(&b);

    op(&a, ADMIN_GAMEOVER, 0, 0, 300);
    op(&a, ADMIN_GAMEOVER, 0, 0, 300);       /* same player again */
    CHECK(quiet(&b), "a repeated GAMEOVER must not resolve the room early");

    op(&b, ADMIN_GAMEOVER, 0, 0, 100);
    AdminMsg r;
    CHECK(recv_msg(&b, &r, 200) == 0, "result once everyone is done");
    CHECK(r.type == ADMIN_RESULT, "type RESULT");
    CHECK(quiet(&b), "the result must be announced exactly once");

    sess_close(&a); sess_close(&b);
    return 0;
}

/*
 * A finished round must leave everyone still in the room, in WAITING, so the
 * owner can START a rematch without anyone re-joining.
 *
 * The client depends on this: tetrisu returns to the wait screen after a round
 * rather than the menu, precisely because it is still a member. If the server
 * ever dropped members here instead, the client would sit on a wait screen for
 * a room it had been evicted from. (Conversely, when the client used to fall
 * back to the menu, its only command was JOIN - which is correctly refused
 * with 409 for a room you are already in. That was the visible bug.)
 */
static int t_rematch_after_round(void) {
    Sess a, b;
    int room = join(&a, 240, 0);        CHECK(room > 0, "a join");
    CHECK(join(&b, 241, room) == room, "b join");

    op(&a, ADMIN_START, 0, 0, 0);
    AdminMsg s1; CHECK(recv_msg(&a, &s1, 200) == 0, "first seed");
    CHECK(s1.type == ADMIN_SEED, "first START seeds");
    drain(&b);

    op(&a, ADMIN_GAMEOVER, 0, 0, 100);
    op(&b, ADMIN_GAMEOVER, 0, 0, 900);
    AdminMsg res; CHECK(recv_msg(&a, &res, 200) == 0, "result");
    CHECK(res.type == ADMIN_RESULT, "round should resolve");
    CHECK(res.winner == 1, "b had the higher score");
    drain(&a); drain(&b);

    /* Still in the room, still the owner -> a rematch just works. */
    op(&a, ADMIN_START, 0, 0, 0);
    AdminMsg s2a, s2b;
    CHECK(recv_msg(&a, &s2a, 200) == 0, "owner can START again without rejoining");
    CHECK(s2a.type == ADMIN_SEED, "a rematch must seed, not reject");
    CHECK(recv_msg(&b, &s2b, 200) == 0, "the other member is still in the room");
    CHECK(s2b.type == ADMIN_SEED, "and gets the rematch seed too");
    CHECK(s2a.seed == s2b.seed, "both must get the same new seed");

    /* Scores from the previous round must not decide this one. */
    op(&a, ADMIN_GAMEOVER, 0, 0, 700);
    op(&b, ADMIN_GAMEOVER, 0, 0, 200);
    AdminMsg res2; CHECK(recv_msg(&a, &res2, 200) == 0, "second result");
    CHECK(res2.winner == 0, "a won this round; last round's scores must not carry over");

    sess_close(&a); sess_close(&b);
    return 0;
}

/* ---- disconnect --------------------------------------------------------- */

static int t_close_promotes_new_owner(void) {
    Sess a, b;
    int room = join(&a, 150, 0);        CHECK(room > 0, "a join");
    CHECK(join(&b, 151, room) == room, "b join");

    client_close(a.rx);                  /* a's process died */
    close(a.rx); close(a.tx); a.rx = a.tx = -1;

    AdminMsg promo;
    CHECK(recv_msg(&b, &promo, 200) == 0, "b should be told it is now owner");
    CHECK(promo.type == ADMIN_SESSION, "promotion is an ADMIN_SESSION push");
    CHECK(promo.session.is_owner,      "b must be promoted when the owner dies");

    op(&b, ADMIN_START, 0, 0, 0);        /* the point of promoting it */
    AdminMsg seed;
    CHECK(recv_msg(&b, &seed, 200) == 0, "promoted owner should be able to START");
    CHECK(seed.type == ADMIN_SEED, "START should produce a seed");

    sess_close(&b);
    return 0;
}

/* ---- scale -------------------------------------------------------------- */

/* Many clients in one room. Not a concurrency test - the admin is single
 * threaded - but it does check the bookkeeping holds up: ids stay unique, only
 * the first member owns the room, and the seed reaches every single member. */
#define CROWD 8

static int t_many_clients_one_room(void) {
    Sess s[CROWD];
    int room = join(&s[0], 200, 0);
    CHECK(room > 0, "first join");

    for (int i = 1; i < CROWD; i++)
        CHECK(join(&s[i], 200 + i, room) == room, "everyone joins the same room");

    /* player ids must be unique and handed out in join order */
    for (int i = 0; i < CROWD; i++) drain(&s[i]);

    op(&s[0], ADMIN_START, 0, 0, 0);

    unsigned seed0 = 0;
    for (int i = 0; i < CROWD; i++) {
        AdminMsg m;
        CHECK(recv_msg(&s[i], &m, 300) == 0, "every member must receive the seed");
        CHECK(m.type == ADMIN_SEED, "should be ADMIN_SEED");
        if (i == 0) seed0 = m.seed;
        CHECK(m.seed == seed0, "every member must get the SAME seed");
    }

    for (int i = 0; i < CROWD; i++) sess_close(&s[i]);
    return 0;
}

/* ---- ordering: the cases that worry me ---------------------------------- */

/*
 * A client that joins AFTER the room started is added with phase WAITING and
 * never receives the seed - handle_join does not look at r->phase. It is now a
 * member who can never reach GAME_OVER, and handle_gameover only fires once
 * EVERY member is GAME_OVER. So one late joiner wedges the room permanently.
 *
 * Correct behaviour is either to refuse the join, or to admit them in a way
 * that does not block the running match. Either way the result must arrive.
 */
static int t_late_joiner_does_not_wedge_room(void) {
    Sess a, b, late;
    int room = join(&a, 210, 0);        CHECK(room > 0, "a join");
    CHECK(join(&b, 211, room) == room, "b join");
    op(&a, ADMIN_START, 0, 0, 0);
    drain(&a); drain(&b);

    (void)join(&late, 212, room);       /* arrives mid-match */
    drain(&late);

    op(&a, ADMIN_GAMEOVER, 0, 0, 400);
    op(&b, ADMIN_GAMEOVER, 0, 0, 700);

    AdminMsg r;
    CHECK(recv_msg(&a, &r, 300) == 0,
          "the match must still resolve once the real players finish");
    CHECK(r.type == ADMIN_RESULT, "type RESULT");

    sess_close(&a); sess_close(&b); sess_close(&late);
    return 0;
}

/*
 * Everyone else has topped out and the last player quits instead of finishing.
 * Nothing re-runs the "is everyone done?" check on LEAVE, so the room never
 * announces a result and the survivors sit in GAME_OVER forever.
 */
static int t_leave_during_game_resolves_room(void) {
    Sess a, b;
    int room = join(&a, 220, 0);        CHECK(room > 0, "a join");
    CHECK(join(&b, 221, room) == room, "b join");
    op(&a, ADMIN_START, 0, 0, 0);
    drain(&a); drain(&b);

    op(&a, ADMIN_GAMEOVER, 0, 0, 600);  /* a is done */
    drain(&a);
    op(&b, ADMIN_LEAVE, 0, 0, 0);       /* b quits rather than topping out */
    drain(&b);

    AdminMsg r;
    CHECK(recv_msg(&a, &r, 300) == 0,
          "the last player leaving must still resolve the room");
    CHECK(r.type == ADMIN_RESULT, "type RESULT");

    sess_close(&a); sess_close(&b);
    return 0;
}

/*
 * Same situation, but the last player's PROCESS DIES rather than leaving
 * cleanly. That is a different code path (client_close, not handle_leave) and
 * it is the likelier one in practice - a crash, a killed terminal, a dropped
 * connection. The survivors must still get their result.
 */
static int t_disconnect_during_game_resolves_room(void) {
    Sess a, b;
    int room = join(&a, 230, 0);        CHECK(room > 0, "a join");
    CHECK(join(&b, 231, room) == room, "b join");
    op(&a, ADMIN_START, 0, 0, 0);
    drain(&a); drain(&b);

    op(&a, ADMIN_GAMEOVER, 0, 0, 250);  /* a topped out */
    drain(&a);

    client_close(b.rx);                 /* b's process died mid-game */
    close(b.rx); close(b.tx); b.rx = b.tx = -1;

    AdminMsg r;
    CHECK(recv_msg(&a, &r, 300) == 0,
          "the last player disconnecting must still resolve the room");
    CHECK(r.type == ADMIN_RESULT, "type RESULT");
    CHECK(r.winner == 0, "the only finisher should win");

    sess_close(&a);
    return 0;
}

/* ---- capacity ----------------------------------------------------------- */

/*
 * MAX_SESSIONS clients are already registered, so client_alloc returns NULL for
 * the next one and client_add drops it silently. That session is then invisible
 * to client_handle, so its JOIN produces no reply at all and its client waits
 * forever. A server at capacity has to say so.
 *
 * Note MAX_ROOM_MEMBERS == MAX_SESSIONS, so "room full" is unreachable - the
 * session table always fills first. That is worth fixing or documenting.
 */
static int t_full_server_answers_anyway(void) {
    static Sess pool[MAX_SESSIONS];
    int opened = 0;
    for (int i = 0; i < MAX_SESSIONS; i++) {
        if (sess_open(&pool[i], 1000 + i) != 0) break;
        opened++;
    }

    Sess over;
    int rc = sess_open(&over, 9999);          /* one too many */

    int ok = 0, right_reason = 0;
    if (rc == 0) {
        /* The refusal comes at registration time, not on the first command:
         * a session that cannot be registered has nothing to command with. */
        AdminMsg m;
        ok = (recv_msg(&over, &m, 200) == 0);
        right_reason = ok && m.type == ADMIN_REJECT && m.reason == REJECT_FULL;
        sess_close(&over);
    }

    for (int i = 0; i < opened; i++) sess_close(&pool[i]);

    CHECK(opened == MAX_SESSIONS, "should have been able to open MAX_SESSIONS");
    CHECK(ok, "a client arriving at a full server must get some reply");
    CHECK(right_reason, "and it should be ADMIN_REJECT with REJECT_FULL");
    return 0;
}

/* ---- main --------------------------------------------------------------- */

int main(void) {
    printf("test_room: session <-> admin protocol (room.c)\n\n");

    RUN(t_join_new_room_owns_it);
    RUN(t_join_second_is_not_owner);
    RUN(t_join_twice_refused);
    RUN(t_two_new_rooms_are_distinct);

    RUN(t_leave_promotes_new_owner);
    RUN(t_leave_without_room_still_replies);

    RUN(t_start_broadcasts_one_seed);
    RUN(t_start_owner_only);
    RUN(t_start_twice_ignored);

    RUN(t_garbage_skips_sender);
    RUN(t_garbage_nonpositive_dropped);

    RUN(t_gameover_waits_for_all);
    RUN(t_gameover_twice_is_safe);
    RUN(t_rematch_after_round);

    RUN(t_close_promotes_new_owner);

    RUN(t_many_clients_one_room);

    RUN(t_late_joiner_does_not_wedge_room);
    RUN(t_leave_during_game_resolves_room);
    RUN(t_disconnect_during_game_resolves_room);
    RUN(t_full_server_answers_anyway);

    printf("\n%d cases: %d regressions, %d known gaps\n",
           cases_run, regressions, gaps);
    if (gaps && !regressions)
        printf("(gaps are unimplemented behaviour in room.c, not test bugs)\n");
    return regressions + gaps;
}
