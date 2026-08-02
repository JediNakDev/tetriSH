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
 * instead of only when a real server happens to misbehave. */
typedef enum
{
    MOCK_NORMAL = 0, /* join works; START begins a game                  */
    MOCK_SLOW_START, /* join works; the "owner" waits ~3 s before starting
                      * - use this to see the wait screen actually wait   */
    MOCK_NOT_OWNER,  /* we are not the owner: START does nothing, the game
                      * begins on its own after ~5 s, as if someone else
                      * pressed it. The case the real client cannot detect */
    MOCK_DISCONNECT, /* transport dies a few seconds in                   */
} MockScenario;

void client_mock_init(Client *c);
void mock_set_scenario(MockScenario s);

/* Backend hooks, called by net.c when Client.mock is set. */
int mock_join(Client *c, uint8_t room_id);
int mock_leave(Client *c);
int mock_start(Client *c);
ClientEvent mock_service(Client *c);

/* Milliseconds until the mock next wants servicing; -1 if it is idle. The
 * event loop folds this into its poll() timeout, which is how a backend with
 * no file descriptor still gets to drive time forward. */
int mock_next_timeout_ms(const Client *c);

#endif /* TETRISU_MOCK_H */
