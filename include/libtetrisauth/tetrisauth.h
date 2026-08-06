#ifndef LIBTETRISAUTH_H
#define LIBTETRISAUTH_H

/*
 * tetrisauth.h - the pre-auth exchange, owned end to end.
 *
 * This is the whole surface src/tetrisd/session.c sees. libtetrisauth owns the
 * client socket from the moment session_accept() returns until the client is
 * an account or an accepted guest; only then does session_main() enter its
 * poll loop. Below that line it owns its own recv/reply loop, the three
 * methods, the credential split, the database query and its deadline, PBKDF2,
 * the token in the 200 body, every status code, the attempt counter and both
 * scrubs. session.c never formats an auth response and never learns that 404
 * and 409 exist.
 *
 * The status table, the attempt-counting rule, the `user` schema, the startup
 * ordering and the .tetrishrc key set are in docs/libtetrisauth.md. What is
 * here is what a reader of session.c needs in order to not break this.
 *
 *
 * THE SEAM, AND THE ONE INVARIANT IT REPLACES
 *
 * A pre-loop call, not a gate inside the dispatch switch. That is the whole
 * decision, and it exists to make one specific illegal state unrepresentable
 * rather than guarded.
 *
 * The earlier design (issue #48 decision 4) put a pre-auth flag on Session and
 * held it correct with one early return at the top of session_dispatch() plus
 * an assertion in the ADMIN_SESSION arm. That is two variables with four
 * states, one of them illegal, and the reader has to reconstruct why the
 * illegal one cannot happen. Here there is no flag: the poll loop cannot start
 * until tauth_login() has returned TAUTH_OK, so BEING IN THE LOOP IS THE PROOF
 * OF AUTHENTICATION. There is no field on Session, nothing in SessionState, no
 * SessionPhase value, no session_is_authed(), and no early return that must
 * never be deleted.
 *
 * The one thing that can still break it is moving the call. Nothing catches
 * that, by construction, which is why it is stated here and commented at the
 * call site rather than asserted anywhere.
 *
 *
 * WHAT session.c CONTAINS, IN FULL
 *
 *   #include "libtetrisauth/tetrisauth.h"
 *
 *   // after session_accept() succeeds, before the poll loop:
 *   if (tauth_login(&sh) != TAUTH_OK) {
 *       session_close(&sh); close(client_fd); close(admin_fd); return;
 *   }
 *
 *   // in session_dispatch(), beside the other method arms:
 *   if (tauth_offer(req, &s->session)) return;
 *
 *   // in the JOIN arm, after `out` is built:
 *   tauth_name(out.name, sizeof out.name);
 *
 * session_dispatch() keeps its signature and its void return. Session keeps
 * its four members. session_reset() is untouched. session_push_reject() is not
 * renamed. The POLLIN arm is untouched. SessionPhase and its comment are
 * untouched. include/tetrisd/session.h is untouched.
 *
 * Outside this file the effort costs one field on AdminMsg
 * (char name[MAX_PLAYER_NAME]) and the pre-marked line at room.c:365, which
 * becomes "use the supplied name if non-empty, else Player %d". That line and
 * the comment above room.c:37 were written by this file's author before auth
 * existed and name this exact change; the stamp lands where he said to put it.
 *
 * The stamp is MEMORYLESS. room.c falls back to "Player %d" on an empty name,
 * so a forgotten tauth_name() degrades to today's behaviour rather than
 * shipping an uninitialised roster. Nothing here has to be remembered in order
 * for auth to keep working.
 *
 *
 * IT BLOCKS, AND THAT IS THE FEATURE
 *
 * tauth_login() blocks for as long as the exchange takes, and there is nothing
 * for this process to do meanwhile. The session binary serves exactly one
 * client; pre-auth that client is sitting on a login screen waiting for the
 * answer. The gravity tick is already wrapped in
 * `if (phase == SESSION_PLAYING)` and a pre-auth session is not playing, so
 * the tick body is a no-op. The admin thread only speaks to a session that
 * first sent an ADMIN_JOIN. Every client is its own forked process, so
 * blocking one blocks nobody else.
 *
 * The ~2s database deadline is real and lives INSIDE this library, as a
 * private poll() on the runner socket. session.c never sees an fd, a state
 * machine or a third timeout.
 *
 * The one exception, checked rather than assumed: room.c's client_add() sends
 * an unsolicited ADMIN_REJECT/REJECT_FULL when the session table is full, to a
 * session that has sent nothing. Nobody is polling the admin fd during
 * pre-auth, so that message waits in the socketpair. It is a fixed-size record
 * on a stream with kernel buffering; nothing is lost, and the first loop
 * iteration after tauth_login() returns picks it up. The visible effect is
 * that the 255th concurrent client logs in first and is told the server is
 * full second.
 *
 * Unchanged from today and deliberately not fixed here: a client that
 * completes the handshake and then says nothing holds a session process
 * forever, blocked in session_recv(). It does exactly that today, blocked in
 * the poll loop with a tick that does nothing. An idle deadline is a
 * session-lifecycle question, not an auth one.
 *
 *
 * THE COSTS, STATED SO THEY ARE ARGUED RATHER THAN DISCOVERED
 *
 * 1. libtetrisauth links libtetrissh and libhtttp. It is not a hash-and-query
 *    library, it is a protocol participant. That is heavier than the pieces
 *    designed in #45/#46/#47 implied, and it is the price of session.c never
 *    formatting a response. The deciding argument is not line count: the 200
 *    carries a token in its body (#46), so a "return a verdict, caller
 *    replies" seam would have to hand back a status AND a body, which means
 *    either an out-parameter buffer in his frame or widening
 *    session_push_reject() to carry bodies. Owning the writes deletes both.
 *
 * 2. The control flow is opaque. Auth's cost is invisible in session.c, which
 *    is exactly what a self-contained entry point buys and exactly what it
 *    costs. If auth ever needs to interleave with something in that loop, this
 *    shape does not bend; it gets replaced.
 *
 *
 * STATE LIVES HERE, AS FILE-STATICS, AND WHY THAT IS NOT A SMELL
 *
 * The display name, the guest flag and the attempt counter are file-static in
 * this library's translation unit. Nothing is on Session, because that would
 * be state the session author has to remember not to reset, memcpy or clear -
 * which is the leak this seam exists to prevent.
 *
 * File-static state is normally a smell. It is not one here because THE
 * SESSION BINARY IS ONE PROCESS SERVING EXACTLY ONE CLIENT FOR ITS ENTIRE
 * LIFE: tetrisd forks and execs it per accept, and session.c's own header
 * comment says so. One process, one identity. There is no second instance for
 * a global to collide with. The alternative that avoids it - an opaque auth_t
 * the session author declares and threads through - costs a member on his
 * struct, a line in session_reset() and an extra parameter, all to model a
 * multiplicity that cannot exist.
 *
 * Nothing here ever resets. The counter is cumulative for the life of the
 * connection, and a new connection is a new process. There is deliberately no
 * tauth_reset_for_test(): a test that wants a fresh counter or a different
 * auth_max_attempts gets one by forking, because that is the shape that ships.
 *
 * THIS BLOCK GAINS NO MEMBER DESCRIBING WHETHER THE DATABASE OR THE JWT SECRET
 * IS REACHABLE. The one-process-one-client argument makes such a field look
 * harmless, which is exactly why it needs saying: a cached "the database is
 * down" would still be wrong within one connection, and it would be a
 * degradation that never recovers. Reachability is discovered by the login
 * that needs it, every time, and nothing anywhere caches the answer. That is
 * what makes recovery from an outage automatic and free.
 *
 *
 * WHAT THIS LIBRARY DOES NOT DO
 *
 * It never verifies a token. tetriSH mints a JWT into the LOGIN/REGISTER 200
 * body and the client discards it (#46 decision 5). There is no RESUME method,
 * no fourth arm on the gate, no client-side token storage, and no 401-on-expiry
 * path. Users log in on every launch. jwt_verify() exists and is exercised only
 * by tests, because the token layer is built to a real standard for a reuse
 * project, not for anything here - see include/libtetrisauth/jwt.h.
 *
 * It gates no capability. A guest and a logged-in user can do exactly the same
 * things (#48 decision 10). The only observable effect of logging in is that
 * the roster shows your username instead of "Player N", which is why
 * tauth_name() exists at all.
 *
 * A GUEST TOUCHES NO DATABASE, NO SOCKET UNDER db_ipc, AND NO FILE UNDER
 * db_dir. That is Invariant A (#52 decision 6), and it is what makes "the
 * database is down but the game still works" true rather than hoped for. It is
 * guarded by a test that runs with the database provably absent - the one test
 * in the suite that cannot be skipped into uselessness, because it REQUIRES
 * the runner's absence. A future change that consults the database from the
 * guest path for any reason (a display-name lookup, a nickname reservation, an
 * audit row) breaks it.
 *
 * Author: libtetrisauth, issue #43. Seam decided in #55.
 */

#include <stdbool.h>
#include <stddef.h>

#include "libhtttp/htttp.h"
#include "libtetrissh/tetrissh.h"
#include "libcommon/sessionstate.h"

/* tauth_login()'s two outcomes. An anonymous enum rather than a typedef: this
 * header exports three functions and no types, so nothing of ours can end up
 * as a member of one of his structs. */
enum {
    TAUTH_OK   = 0, /* the client is an account or an accepted guest */
    TAUTH_DROP = 1  /* hung up, or burned auth_max_attempts          */
};

/*
 * Run the pre-auth exchange to completion. Call once, after session_accept()
 * succeeds and before the poll loop; the loop must not start until this
 * returns TAUTH_OK.
 *
 * Blocks. It owns its own recv/reply loop on sh and answers on the wire
 * itself, sending 200/400/401/404/409/500 as the exchange requires. "Still
 * pre-auth" never escapes: that is a loop iteration in here, not a return
 * value. The caller sees exactly two outcomes.
 *
 * On TAUTH_DROP the caller closes as it already does for a client that hung
 * up. Nothing is left half-initialised: sh is untouched apart from the frames
 * that crossed it, and this library holds no resource that outlives the call.
 *
 * It reads <root>/.tetrishrc on its first call - here, after the handshake, in
 * a process that has already forked and exec'd twice - and never in the
 * caller's startup. That placement is deliberate: the session binary has no
 * startup this library is entitled to add code to.
 *
 * The credentials land in this library's own stack buffer and are
 * explicit_bzero'd a few lines later, in one function with one exit. session.c
 * has no relationship to the plaintext at all, and there is no "the scrub must
 * sit in this arm" obligation anywhere in his file.
 */
int tauth_login(session_t *sh);

/*
 * One dispatch arm: a LOGIN, REGISTER or GUEST arriving AFTER tauth_login()
 * has returned. Returns true if it consumed the method, false if the request
 * is none of its business, so the call is a guard at the top of the existing
 * switch and nothing below it changes.
 *
 * IT ALWAYS REFUSES, WITH 409, IN EVERY STATE. Identity is fixed by the
 * pre-auth exchange and never changes for the life of the connection: a player
 * who chose guest, or who was dropped to guest by a 500, is a guest until they
 * reconnect. #48 decision 3 originally kept guest non-terminal and this
 * overturns it; the argument and its cost are on #48, and the cost is real -
 * tetrisu has no reconnect (#61), so one transient 500 at launch means a whole
 * session as a guest.
 *
 * What that buys is that this function has no exchange, no branch on
 * SessionState, no path that can consume an attempt, AND THEREFORE NO WAY TO
 * DROP THE CONNECTION. The previous design had to send a final 401 and then
 * shutdown(SHUT_RDWR) on the session fd, because the counter is shared and
 * never resets (#56) so an upgrade path that could not drop was an unlimited
 * password oracle, and because session_dispatch()'s void return meant the drop
 * could not travel any other way. That mechanism is deleted rather than
 * documented, which is the whole point of the change: it was the one piece of
 * this library that had to be re-derived to be understood.
 *
 * The st parameter is no longer read. It is kept because removing it rewrites
 * the call site in session.c, and a signature churn in his file to delete one
 * unused argument is a worse trade than an argument that is documented as
 * unused. It also costs nothing to start reading again if a future state ever
 * needs a different answer than 409.
 *
 * IT STILL EXISTS, AND DELETING THE CALL IS NOT THE SAME CHANGE. Without it a
 * post-login LOGIN falls through the whole dispatch switch to the bottom,
 * where an unknown method is ignored, and the client waits for a response that
 * never comes. Something has to answer.
 *
 * It scrubs req->body in place before returning, casting away the const on
 * htttp_request_t::body. Refusing the request does not unread it: the
 * credentials genuinely do land in his buf[] on this path, it is his recv that
 * read them, so the scrub cannot be moved, only made invisible. By the time
 * control comes back the plaintext is gone, so there is no arm it has to sit
 * in and no early break that can skip it.
 *
 * This signature has no session_t, yet the function writes a response. The
 * session is the one tauth_login() was handed, retained in the same
 * file-static block as everything else here on the same one-process-one-client
 * justification. Do it that way, or come back and change this header - do not
 * widen the call site. Rejected: returning the status and letting
 * session_push_reject() send it, which is a line in his file and teaches it
 * that 409 exists.
 */
bool tauth_offer(const htttp_request_t *req, const SessionState *st);

/*
 * This client's roster display name into dst, or "" for a guest. Never fails,
 * never blocks, never touches a socket.
 *
 * Stamped onto ADMIN_JOIN because the username is known only in the session
 * process and room.c runs in the tetrisd process, so AdminMsg is the only
 * channel between them. Rejected: an ADMIN_IDENT message at auth time (a new
 * enum value, a new arm in client_handle(), a new handler in room.c - strictly
 * more of his code - plus an invented "identify before you join or the roster
 * is wrong" ordering hazard); a name field on SessionState (that struct is
 * memcpy'd onto the wire, so it is a protocol change on both ends); and this
 * library building the ADMIN_JOIN itself (JOIN is his method and the
 * socketpair is his channel).
 *
 * dst must be MAX_PLAYER_NAME, which is 16 including the NUL. That is where
 * the 1..15 character username cap comes from, and it is enforced at
 * REGISTER with a 400 rather than by truncating here: two players could
 * truncate to the same string, and a roster that silently renames people is
 * worse than a registration that refuses a long name up front.
 */
void tauth_name(char *dst, size_t cap);

#endif /* LIBTETRISAUTH_H */
