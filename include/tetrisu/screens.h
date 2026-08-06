#ifndef TETRISU_SCREENS_H
#define TETRISU_SCREENS_H

/*
 * screens.h - the lobby UI, everything up to the moment the game starts.
 *
 * Screens read a Client and call client_* on it. They never touch a socket, so
 * the same code drives the real server and the mock backend.
 *
 * Two flavours of screen live here, and the difference matters:
 *
 *   - BLOCKING screens (connect, main menu, join). They use libtetrisui's modal
 *     widgets and sit in wgetch(). Safe because the server cannot send us
 *     anything before we join a room: every push path in tetrisd requires
 *     either room membership or SESSION_PLAYING.
 *
 *   - The WAIT screen. Once JOIN is sent the server may push at any moment,
 *     and for a non-owner the arrival of UPD_GAME is the ONLY notification
 *     that the game began. It therefore runs its own poll() loop with ncurses
 *     in nodelay mode and must not call any libtetrisui modal.
 */

#include "tetrisu/client.h"

/* Result of a lobby screen, so main() can drive the state machine without
 * inspecting Client.phase and re-deriving what just happened. */
typedef enum
{
    SCR_QUIT = 0,     /* user asked to leave the program        */
    SCR_BACK,         /* user cancelled; go up one screen       */
    SCR_OK,           /* screen completed normally              */
    SCR_GAME_START,   /* the game is running - hand off to Phase 3 */
    SCR_DISCONNECTED, /* transport died                         */
    SCR_AUTH_OK,      /* authenticated (LOGIN/REGISTER/GUEST), carry on.
                       * One value for all three methods (#50): the state
                       * machine in tetrisu.c does not branch on which one
                       * got you here. */
} ScreenResult;

/*
 * Connect + handshake, with a real progress panel. host/port are seeded from
 * the command line and editable. On SESSION_ERR_AUTH the message distinguishes
 * a rejected certificate from an unreachable server - the reason libtetrisui gained
 * tetrisui_progress_step().
 */
ScreenResult screen_connect(Client *c, const char *host, int port,
                            const char *ca_path);

/*
 * The auth gate: mode choice (LOGIN/REGISTER/GUEST) -> credential form ->
 * result (#50). Blocking-modal like the rest of this file, EXCEPT that the
 * wait for a reply is poll-shaped, not a blocking session_recv() - the mock
 * backend has no fd, only a tick, and a bare blocking call would hang
 * --mock forever on the mode-choice screen (#62). Called once, right after
 * screen_connect()/client_mock_init() leave the client CLI_CONNECTED, and
 * again from the lobby menu for a guest who chooses to log in (#57 - the
 * guest-upgrade arm). Returns SCR_AUTH_OK, SCR_QUIT (user backed out before
 * ever authenticating - only possible the first time, since a guest upgrade
 * has somewhere to cancel back TO) or SCR_DISCONNECTED.
 */
ScreenResult screen_auth(Client *c);

/*
 * The guest-upgrade arm (#57 section 2): LOGIN / REGISTER only, no GUEST
 * item (already one), and cancelling the mode choice returns SCR_BACK to
 * the lobby rather than SCR_QUIT - there is somewhere to go back to this
 * time. Called from screen_main_menu(), gated the same way tauth_offer()
 * gates it server-side: CLI_CONNECTED and, once have_session, room_id ==
 * ROOM_NONE. That mirror is an affordance, not a mechanism - the server
 * still enforces it, and a drifted copy just means a 409 credential_flow()
 * already renders correctly (#57).
 */
ScreenResult screen_auth_upgrade(Client *c);

/* Create room / join by id / log in (guest upgrade, #57) / quit. */
ScreenResult screen_main_menu(Client *c);

/* Ask for a room id and send JOIN. room_id 0 creates a new room. */
ScreenResult screen_join_room(Client *c);

/*
 * Sit in the room until the game starts, the user leaves, or the link dies.
 * The only poll-aware screen; see the note above.
 */
ScreenResult screen_wait_start(Client *c);

#endif /* TETRISU_SCREENS_H */
