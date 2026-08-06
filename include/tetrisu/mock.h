#ifndef TETRISU_MOCK_H
#define TETRISU_MOCK_H

/*
 * mock.h - the fake backend, for developing and demoing the UI with no server.
 *
 * BallotBox does this too (src/ballotu/mock.c), but there the screens call the
 * mock directly, so the mock IS the application and there is no real path. Here
 * the mock sits behind the same Client interface as net.c, selected by
 * Client.mock, so the screens cannot tell the difference and the real receive
 * logic stays exercised and shippable.
 *
 * The mock is not a stub: it runs the actual rules engine (libtetrisbrain) on a
 * real 50 ms timer, so the states the UI sees - and the GameState the Phase 3
 * renderer will draw - are the same shape the server produces.
 */

#include "tetrisu/client.h"

/* Scripted situations, so the awkward UI states are reachable on demand
 * instead of only when a real server happens to misbehave.
 *
 * Auth and room scenarios are orthogonal, and they stay in one enum with one
 * argument anyway (#62): every scenario answers all three auth methods with
 * 200 on the first attempt unless its row below says otherwise, so
 * normal/slow/notowner/drop are unaffected by the six auth scenarios and
 * vice versa. What that gives up is a run like "two wrong passwords, then a
 * mid-game drop" - nobody needs it: an auth scenario's job ends at the
 * lobby, a room scenario's begins there.
 *
 * Situations, never numbers (#62 section 4). A scripted status sequence
 * (`--mock 401,401,500`) was rejected: it asserts nothing checkable and can
 * script a status set the server never produces. Every value below is a
 * knowable, falsifiable claim - "does a wrong password produce 401" has an
 * answer in #47 - checked against mock_auth() in mock.c, which is never
 * shown a credential and so cannot become a second reading of #56's rule.
 */
typedef enum
{
    MOCK_NORMAL = 0, /* join works; START begins a game                  */
    MOCK_SLOW_START, /* join works; the "owner" waits ~3 s before starting
                      * - use this to see the wait screen actually wait   */
    MOCK_NOT_OWNER,  /* we are not the owner: START does nothing, the game
                      * begins on its own after ~5 s, as if someone else
                      * pressed it. The case the real client cannot detect */
    MOCK_DISCONNECT, /* transport dies a few seconds in                   */

    /* --- auth scenarios (#62) --- */
    MOCK_BADPASS,  /* LOGIN -> 401 (wrong password); REGISTER/GUEST -> 200.
                    * The counted failure that re-opens on the password
                    * field; keep submitting to see auth_fails climb and
                    * #57's warning appear from the second one. */
    MOCK_NOUSER,   /* LOGIN -> 404 (no such user); REGISTER/GUEST -> 200.
                    * The other counted failure - re-opens on the username
                    * field, and only visible as distinct from badpass. */
    MOCK_TAKEN,    /* REGISTER -> 409 (duplicate username), uncounted;
                    * LOGIN/GUEST -> 200. */
    MOCK_DBDOWN,   /* LOGIN/REGISTER -> 500 after a ~2 s delay (#44's real
                    * deadline, so the "checking..." state is actually
                    * seen); GUEST -> 200 with no delay, because a guest
                    * opens no database connection at all (#52 Invariant
                    * A). Draws the automatic downgrade-to-guest screen. */
    MOCK_CONFLICT, /* every method -> 409. Models the guest-upgrade arm:
                    * already authenticated, or not SESSION_IDLE - #57's one
                    * ambiguous 409 cell (REGISTER during upgrade). */
    MOCK_CAPDROP,  /* LOGIN -> 401, then a faked disconnect on the second
                    * LOGIN; REGISTER/GUEST -> 200. What auth_max_attempts
                    * exhaustion does to the process (#61) - the "second
                    * refusal" is a demo timing, not a mirror of the real
                    * cap, same family as NOT_OWNER_MS below. */
} MockScenario;

void client_mock_init(Client *c);
void mock_set_scenario(MockScenario s);

/* Backend hooks, called by net.c when Client.mock is set. */
int mock_join(Client *c, uint8_t room_id);
int mock_leave(Client *c);
int mock_start(Client *c);
ClientEvent mock_service(Client *c);

/*
 * Answer an in-flight LOGIN/REGISTER/GUEST (m = c->auth_pending, already set
 * by the caller). The credentials are deliberately NOT a parameter: the mock
 * cannot decide whether a password is right because it is never shown one,
 * which is what stops it becoming a third implementation of #56's status
 * rule. The scenario picks the situation; the situation picks the status.
 * Delivered on a later mock_service() as CLI_EV_AUTH_REPLY (or
 * CLI_EV_DISCONNECT for MOCK_CAPDROP's second LOGIN), never synchronously -
 * matching how the real backend's reply always arrives as an event.
 */
int mock_auth(Client *c, AuthMethod m);

/* Milliseconds until the mock next wants servicing; -1 if it is idle. The
 * event loop folds this into its poll() timeout, which is how a backend with
 * no file descriptor still gets to drive time forward. */
int mock_next_timeout_ms(const Client *c);

#endif /* TETRISU_MOCK_H */
