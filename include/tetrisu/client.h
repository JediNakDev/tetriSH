#ifndef TETRISU_CLIENT_H
#define TETRISU_CLIENT_H

/*
 * client.h - everything tetrisu knows, and the only way it talks to a server.
 *
 * The screens render from a Client and call the functions below; they never
 * touch a socket, a frame buffer or libhtttp. That split is what lets the same
 * screens run against the real server or against the mock backend in mock.c.
 *
 * WHAT THE SERVER TELLS US:
 *   UPD_GAME     - the board, every 50 ms while the room is PLAYING
 *   UPD_SESSION  - phase / room / player id / owner, on every lobby change
 *   UPD_RESULT   - the winning player_id when a round ends
 *   a response   - 403/409/429 when a command is refused
 *
 *   All but the last are pushed REQUESTS, because they are unsolicited; a
 *   refusal is a RESPONSE, because it answers a command we just sent. So
 *   client_service() parses both shapes.
 *
 *   assume_owner is the fallback for the window before the first UPD_SESSION
 *   arrives: once have_session is true, session.is_owner is authoritative and
 *   the inference is ignored.
 *
 * Author: Phatsakorn Ukanchanakitti
 */

#include <stdbool.h>
#include <stdint.h>

#include "libtetrissh/tetrissh.h"
#include "libcommon/gamestate.h"
#include "libcommon/sessionstate.h"

/* Where this client believes it is. Distinct from SessionPhase, which is the
 * server's view: these are the states the UI actually branches on, and some of
 * them (CONNECTED vs WAITING) the server never reports. */
typedef enum
{
    CLI_DISCONNECTED = 0,
    CLI_CONNECTED, /* handshake done, not in a room                     */
    CLI_WAITING,   /* JOIN sent; waiting for the owner to START         */
    CLI_PLAYING,   /* first UPD_GAME seen - the game is running         */
    CLI_GAME_OVER,
} ClientPhase;

/* Which of the three libtetrisauth methods a reply is answering, or
 * AUTH_NONE if none is in flight. Two jobs (#57): it scopes auth_fails to
 * auth responses (a 401 answering JOIN would be a server bug, not a bad
 * password), and it is the bit that tells "409, name taken" from "409,
 * already authenticated" apart - the status line alone cannot, and the
 * server sends no body to say. Single-slot: safe only because the auth
 * screens are modal and never have two auth requests outstanding at once. */
typedef enum
{
    AUTH_NONE = 0,
    AUTH_LOGIN,
    AUTH_REGISTER,
    AUTH_GUEST,
} AuthMethod;

/* What client_service() folded into the Client on this call. */
typedef enum
{
    CLI_EV_NONE = 0,   /* nothing usable arrived (bad frame, partial, etc.) */
    CLI_EV_GAME,       /* game was updated from an UPD_GAME push            */
    CLI_EV_SESSION,    /* session was updated from an UPD_SESSION push      */
    CLI_EV_RESULT,     /* the round ended; see last_winner                  */
    CLI_EV_REJECT,     /* the server refused a command; see last_reject     */
    CLI_EV_DISCONNECT, /* transport is dead; the caller must stop           */
    CLI_EV_AUTH_OK,    /* LOGIN/REGISTER/GUEST succeeded (2xx); see auth_reply */
    /* A backend answered an in-flight auth request, but has not yet decided
     * success/failure or counted it. Both net_service() and mock_service()
     * may return this; client_service() folds it into CLI_EV_AUTH_OK or
     * CLI_EV_REJECT via fold_auth_reply() before returning, so it NEVER
     * escapes client_service() and no caller of client_service() ever sees
     * it (#62) - it exists so the counting/2xx-split logic runs once, shared
     * by both backends, rather than once per backend. */
    CLI_EV_AUTH_REPLY,
} ClientEvent;

typedef struct
{
    /* --- transport --- */
    int fd;       /* connected socket, or -1 in mock mode          */
    session_t sh; /* libtetrissh session (valid when !mock)        */
    bool mock;    /* selects the backend; see mock.c               */

    /* --- what we believe --- */
    ClientPhase phase;
    int room_req;      /* the room id we ASKED for; 0 = "a new one"  */
    bool assume_owner; /* inferred: room_req == 0 => we created it,
                        * so we are its first member and its owner.
                        * Wrong if the id we named did not exist -
                        * the server creates it and we own it after
                        * all. Harmless: the server discards START
                        * from a non-owner either way.              */

    /* --- what the server told us, if it ever does --- */
    SessionState session; /* meaningful only while have_session        */
    bool have_session;    /* true once a real UPD_SESSION has arrived  */

    /* --- game state, pushed at 20 Hz once playing --- */
    GameState game;
    bool have_game;

    /* Last refusal from the server, as an htttp status (403 not the owner,
     * 409 conflict, 429 full). 0 = nothing refused since it was last read.
     * Refusals arrive as RESPONSES, not pushed requests - they answer a
     * specific command - so client_service parses both shapes. */
    int last_reject;
    int last_winner;      /* player_id from UPD_RESULT; -1 = none yet */
    unsigned frames_seen; /* diagnostic: proves pushes are flowing, and
                           * separates "the network is dead" from "the
                           * renderer is slow" without a debugger      */

    /* --- auth, a property of the CONNECTION, not of a screen (#57) ---
     *
     * tetrisu is not one connection the way a session process is: one
     * tetrisu is one USER, and screen_connect()/the reconnect loop (#61)
     * both call client_connect() more than once in that user's lifetime. A
     * file-static counter, mirroring the server's shape, would survive a
     * connection the server has already forgotten. So this lives here, on
     * Client, and the invariant "no connection implies zero" is enforced on
     * BOTH edges: client_connect()'s memset zeroes it below, and
     * client_disconnect() plus the CLI_EV_DISCONNECT arm in client_service()
     * clear it again on the way out - so a lingering Client never outlives
     * the connection it counted on. */

    /* Consecutive-for-the-life-of-this-connection refusals that counted
     * (#56: 401 and 404 count, 400/409/500 do not, nothing ever resets it).
     * Survives leaving the auth screens and coming back - the mode choice,
     * or GUEST then a later LOGIN from the lobby - because the server does
     * not forget either. */
    int auth_fails;

    /* Which auth method is awaiting a response, AUTH_NONE if none. net.c is
     * the only writer, set at send time - there is no correlation on this
     * wire (JOIN/LEAVE/START have no responses at all), so the in-flight
     * method cannot be recovered from last_reject alone. */
    AuthMethod auth_pending;

    /* The method the last refusal or success answered, so the screen can
     * still read it after client_service() has cleared auth_pending.
     * AUTH_NONE if last_reject/CLI_EV_AUTH_OK did not answer an auth
     * request. */
    AuthMethod auth_reply;

    /* Set for exactly one client_service() call: the one immediately after
     * this call's REJECT was a COUNTED auth 401 (not 404 - the server only
     * shutdown()s behind a wrong-password 401, never a no-such-user 404).
     * Captured and cleared at the top of every real client_service() call
     * (#61), so it answers exactly one question for the NEXT call: "was the
     * event I am about to fold the very last thing this connection said
     * before it died?" That is the only way to tell a cap-exhaustion
     * POLLHUP from every other disconnect - the bit that would prove it
     * (auth_pending) is already cleared by the time the hangup arrives. */
    bool auth_reply_was_401;

    /* Latched true only when the call that returns CLI_EV_DISCONNECT finds
     * auth_reply_was_401 still set from the previous call - i.e. this
     * disconnect is cap-exhaustion, not a dead route. Meaningless once
     * phase != CLI_DISCONNECTED. main()'s reconnect loop (#61) is the only
     * reader. */
    bool reconnect_ok;

    /* Receive buffer. Lives HERE, not on the stack of client_service():
     * htttp parses zero-copy, so req.body points into this array and must
     * stay valid for as long as the parsed message is used. */
    uint8_t rxbuf[SESSION_MAX_FRAME];
} Client;

/* --- lifecycle ---------------------------------------------------------- */

/*
 * Returned by client_connect when the TCP connection itself could not be made.
 *
 * Deliberately NOT SESSION_ERR_IO: libtetrissh returns that for any I/O
 * failure, including a peer that accepts and then closes partway through the
 * handshake - which is exactly what tetrisd does today, because session.c:187
 * still passes a NULL private key. Reusing SESSION_ERR_IO here made the UI
 * report "no route to server" about a server it had just successfully
 * connected to. Kept outside the SESSION_ERR_* range so it cannot collide.
 */
#define CLIENT_ERR_CONNECT (-100)

/* Real backend: TCP connect + tetrissh handshake. Returns 0 on success,
 * CLIENT_ERR_CONNECT if the socket never came up, or the negative
 * SESSION_ERR_* from the handshake so the caller can tell a rejected
 * certificate from a peer that hung up. */
int client_connect(Client *c, const char *ip, int port, const char *ca_path);

/* The mock backend is declared in mock.h, not here: client.h is the interface
 * the screens code against, and it has no business naming a test double. */

void client_disconnect(Client *c);

/* The fd to hand to poll(). -1 in mock mode, which poll() ignores - so one
 * event loop drives both backends with no branch on c->mock. */
int client_fd(const Client *c);

/* --- commands (client -> server) ---------------------------------------- */
/* All return 0 on success, -1 if the frame could not be sent. Arguments go in
 * the body as ONE RAW BYTE, matching the server's body_byte() in session.c. */

int client_join(Client *c, uint8_t room_id); /* 0 = create a new room */
int client_leave(Client *c);
int client_start(Client *c);
int client_move(Client *c, int right);   /* 0 left,  1 right      */
int client_rotate(Client *c, int right); /* 0 left,  1 right      */
int client_drop(Client *c, int hard);    /* 0 soft,  1 hard       */
int client_hold(Client *c);

/* --- auth (client -> server, pre-gate) ----------------------------------- */
/*
 * The three libtetrisauth methods (#55, #50). Body is "username\npassword"
 * for LOGIN/REGISTER, empty for GUEST. Sets auth_pending so client_service()
 * can fold the reply; returns 0 if the frame was sent (or, in mock mode,
 * accepted), -1 if it could not be. The reply itself arrives later as
 * CLI_EV_AUTH_OK or CLI_EV_REJECT from client_service() - poll for it, never
 * block on it (#62): in mock mode there is no fd to block on at all.
 */
int client_login(Client *c, const char *username, const char *password);
int client_register(Client *c, const char *username, const char *password);
int client_guest(Client *c);

/* --- receive (server -> client) ----------------------------------------- */

/*
 * Read and fold in exactly one frame. Call only when poll() reports the fd
 * readable (in mock mode, call on the tick - it synthesises frames).
 * Never blocks longer than one frame.
 */
ClientEvent client_service(Client *c);

/* Human-readable phase, for the status bar. Never returns NULL. */
const char *client_phase_str(ClientPhase p);

#endif /* TETRISU_CLIENT_H */
