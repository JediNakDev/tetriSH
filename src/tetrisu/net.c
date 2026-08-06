/*
 * net.c - the real backend: TCP + tetrissh + htttp.
 *
 * Everything here is the mirror image of tetrisd's session.c. The server
 * accepts and pushes; we connect and receive. Both ends speak the same htttp
 * grammar over the same encrypted framing, and BOTH ends parse requests -
 * UPD_GAME and UPD_SESSION arrive as requests, not responses (see htttp.h).
 *
 * Author: Phatsakorn Ukanchanakitti
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <openssl/crypto.h> /* OPENSSL_cleanse - scrub the typed password */

#include "tetrisu/client.h"
#include "tetrisu/mock.h"
#include "libhtttp/htttp.h"
#include "libtetrisauth/authstatus.h" /* AUTH_STATUS_COUNTS - the one predicate
                                       * both sides of the wire implement; a
                                       * macro, so this costs no link edge */

/* The server dispatches on METHOD alone and ignores the path (session.c
 * session_dispatch). htttp still requires a syntactically valid one, so send
 * the shortest legal path rather than inventing routes the server would not
 * read. htttp.md documents richer paths; adopt them when tetrisd does. */
#define CMD_PATH "/"

/* --- connect ------------------------------------------------------------- */

static int make_connect_socket(const char *ip, int port)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
        return -1;

    struct sockaddr_in srv;
    memset(&srv, 0, sizeof srv);
    srv.sin_family = AF_INET;
    srv.sin_port = htons((unsigned short)port);
    if (inet_pton(AF_INET, ip, &srv.sin_addr) != 1)
    { /* "1.2.3.4" -> binary */
        close(fd);
        return -1;
    }
    if (connect(fd, (struct sockaddr *)&srv, sizeof srv) < 0)
    {
        close(fd);
        return -1;
    }
    return fd;
}

int client_connect(Client *c, const char *ip, int port, const char *ca_path)
{
    memset(c, 0, sizeof *c);
    c->fd = -1;
    c->phase = CLI_DISCONNECTED;
    c->last_winner = -1;

    int fd = make_connect_socket(ip, port);
    if (fd < 0)
        return CLIENT_ERR_CONNECT; /* distinct from a mid-handshake hangup */

    /* Returned verbatim, not squashed to -1: the caller shows a different
     * message for a rejected certificate than for a dead route, and
     * SESSION_ERR_AUTH is the only way to tell them apart. */
    int rc = session_connect(&c->sh, fd, ca_path);
    if (rc != SESSION_OK)
    {
        close(fd);
        return rc;
    }

    c->fd = fd;
    c->phase = CLI_CONNECTED;
    return 0;
}

/* "No connection implies the auth count is zero" (#57), enforced on the exit
 * edge - client_connect()'s memset is the entry edge. Shared by
 * client_disconnect() and client_service()'s CLI_EV_DISCONNECT arm, so a
 * Client that outlives its socket never keeps counting for a connection the
 * server has already forgotten. reconnect_ok is deliberately NOT cleared
 * here: main()'s reconnect loop (#61) reads it before calling
 * client_disconnect(), and the next client_connect()/client_mock_init()
 * memset clears it moments later regardless. */
static void clear_auth(Client *c)
{
    c->auth_fails = 0;
    c->auth_pending = AUTH_NONE;
    c->auth_reply = AUTH_NONE;
    c->auth_reply_was_401 = false;
}

void client_disconnect(Client *c)
{
    if (c->mock)
    {
        c->phase = CLI_DISCONNECTED;
        clear_auth(c);
        return;
    }
    if (c->fd >= 0)
    {
        session_close(&c->sh);
        close(c->fd);
        c->fd = -1;
    }
    c->phase = CLI_DISCONNECTED;
    clear_auth(c);
}

int client_fd(const Client *c)
{
    return c->mock ? -1 : c->fd;
}

/* --- send ---------------------------------------------------------------- */

/* Serialize one request and hand it to the session layer. */
static int send_cmd(Client *c, const char *method, const uint8_t *body,
                    uint32_t body_len)
{
    if (c->fd < 0)
        return -1;

    htttp_request_t req;
    memset(&req, 0, sizeof req);
    snprintf(req.method, sizeof req.method, "%s", method);
    snprintf(req.path, sizeof req.path, "%s", CMD_PATH);
    req.body = body;
    req.body_len = body_len;

    uint8_t out[HTTTP_MAX_FRAME];
    uint32_t out_len = sizeof out;
    if (htttp_serialize_request(&req, out, &out_len) != HTTTP_OK)
        return -1;
    return session_send(&c->sh, out, out_len) == SESSION_OK ? 0 : -1;
}

/* One raw byte of argument. Matches body_byte() on the server: the value is
 * the byte itself, NOT its ASCII digit. Sending "1" instead of 0x01 would read
 * as 49 there. */
static int send_flag(Client *c, const char *method, uint8_t v)
{
    return send_cmd(c, method, &v, 1);
}

int client_join(Client *c, uint8_t room_id)
{
    if (c->mock)
        return mock_join(c, room_id);
    c->room_req = room_id;
    c->assume_owner = (room_id == 0); /* see client.h */
    if (send_flag(c, "JOIN", room_id) != 0)
        return -1;
    c->phase = CLI_WAITING; /* optimistic: no ack exists */
    return 0;
}

int client_leave(Client *c)
{
    if (c->mock)
        return mock_leave(c);
    int rc = send_cmd(c, "LEAVE", NULL, 0);
    c->phase = CLI_CONNECTED;
    c->room_req = 0;
    c->assume_owner = false;
    /*
     * Optimistically drop our room membership, the same way phase is set
     * optimistically above - there is no ack to wait for.
     *
     * This is what lets client_service discard the UPD_GAME frames the server
     * had already queued for us before it saw the LEAVE. Without it those
     * frames are still "ours" as far as the receive path can tell, and the
     * next wait screen gets shoved into a game we walked out of.
     */
    c->session.room_id = ROOM_NONE;
    c->have_game = false;
    return rc;
}

int client_start(Client *c)
{
    return c->mock ? mock_start(c) : send_cmd(c, "START", NULL, 0);
}
int client_move(Client *c, int right)
{
    return c->mock ? 0 : send_flag(c, "MOVE", right ? 1 : 0);
}
int client_rotate(Client *c, int right)
{
    return c->mock ? 0 : send_flag(c, "ROTATE", right ? 1 : 0);
}
int client_drop(Client *c, int hard)
{
    return c->mock ? 0 : send_flag(c, "DROP", hard ? 1 : 0);
}
int client_hold(Client *c)
{
    return c->mock ? 0 : send_cmd(c, "HOLD", NULL, 0);
}

/* --- auth ------------------------------------------------------------- */

/* LOGIN/REGISTER body, per libtetrisauth's contract: "username\npassword",
 * split at the first LF, so the password charset is unconstrained by
 * construction and only the username may not contain one. 15 + 1 + 128 is
 * the largest legal pair (#47); comfortably below that is enough headroom
 * for a client that also enforces the allowlist before ever calling this. */
#define AUTH_BODY_MAX 256

static int send_auth(Client *c, AuthMethod method, const char *wire_method,
                     const char *username, const char *password)
{
    c->auth_pending = method;
    if (c->mock)
        return mock_auth(c, method); /* credentials NOT passed - #62 */

    char body[AUTH_BODY_MAX];
    int n = snprintf(body, sizeof body, "%s\n%s", username, password);
    int rc = (n < 0 || (size_t)n >= sizeof body)
                 ? -1
                 : send_cmd(c, wire_method, (const uint8_t *)body, (uint32_t)n);
    /* The typed password lived here, on our own stack, for exactly this
     * call - scrub it on every exit rather than let it wait for the frame
     * that reuses this stack slot to overwrite it. */
    OPENSSL_cleanse(body, sizeof body);
    return rc;
}

int client_login(Client *c, const char *username, const char *password)
{
    return send_auth(c, AUTH_LOGIN, "LOGIN", username, password);
}

int client_register(Client *c, const char *username, const char *password)
{
    return send_auth(c, AUTH_REGISTER, "REGISTER", username, password);
}

int client_guest(Client *c)
{
    c->auth_pending = AUTH_GUEST;
    if (c->mock)
        return mock_auth(c, AUTH_GUEST);
    return send_cmd(c, "GUEST", NULL, 0);
}

/* --- receive ------------------------------------------------------------- */

/*
 * Decide what an auth reply MEANS: does it count toward the cap, does it
 * clear auth_pending, is it a success. Shared by both backends (#62) - a
 * backend's whole job is to hand back a status, and this is the only place
 * that reads AUTH_STATUS_COUNTS() or compares against 401, so mock.c cannot
 * become a second copy of #56's rule even by accident.
 */
static ClientEvent fold_auth_reply(Client *c)
{
    AuthMethod method = c->auth_pending;
    c->auth_pending = AUTH_NONE;
    c->auth_reply = method;

    int status = c->last_reject;
    if (AUTH_STATUS_COUNTS(status))
    {
        c->auth_fails++;
        /* Only a 401 - never a 404 - is followed by the server's shutdown()
         * (#55, #61): a wrong password burns the connection, a nonexistent
         * user does not. auth_reply_was_401 exists to let the NEXT
         * client_service() call recognise that specific disconnect. */
        if (status == 401)
            c->auth_reply_was_401 = true;
    }

    if (status >= 200 && status < 300)
        return CLI_EV_AUTH_OK;
    return CLI_EV_REJECT;
}

/* Real backend's receive body. Renamed from client_service (#62): the mock
 * backend used to short-circuit past this function entirely
 * (`if (c->mock) return mock_service(c);`), which is exactly where a mock
 * that answered auth would have had to duplicate the counting arm above.
 * Now both backends produce a ClientEvent and client_service() is the only
 * thing that interprets one. */
static ClientEvent net_service(Client *c)
{
    uint32_t len = sizeof c->rxbuf;
    int rc = session_recv(&c->sh, c->rxbuf, &len);

    if (rc == SESSION_ERR_IO || rc == SESSION_ERR_TOOBIG)
    {
        /* TOOBIG on receive is unrecoverable, not just a bad frame: the stream
         * is out of sync and libtetrissh has already marked the session dead
         * (tetrissh.h). Both mean "stop". */
        c->phase = CLI_DISCONNECTED;
        return CLI_EV_DISCONNECT;
    }
    if (rc != SESSION_OK)
        return CLI_EV_NONE; /* NOSPACE/CRYPTO: frame lost, live on */

    /*
     * The server sends BOTH shapes, so try both.
     *
     * State updates are pushed as requests (UPD_GAME / UPD_SESSION /
     * UPD_RESULT) because they are unsolicited. Refusals - and now auth
     * replies - come back as responses, because they answer a command we
     * just sent. Responses are tried first: a status line is unambiguous,
     * whereas a response would not parse as a request anyway.
     */
    htttp_response_t res;
    if (htttp_parse_response(c->rxbuf, len, &res) == HTTTP_OK)
    {
        c->last_reject = res.status;
        /* An auth reply is folded by client_service(), not here (#62) - this
         * function's job stops at "here is the status that arrived". */
        if (c->auth_pending != AUTH_NONE)
            return CLI_EV_AUTH_REPLY;
        return CLI_EV_REJECT;
    }

    htttp_request_t req;
    if (htttp_parse_request(c->rxbuf, len, &req) != HTTTP_OK)
        return CLI_EV_NONE;

    if (strcmp(req.method, "UPD_GAME") == 0)
    {
        /*
         * Exact-length check before the copy.
         *
         * htttp guarantees body_len equals the declared Content-Length and
         * that those bytes are present - but it has no idea what a GameState
         * is. A short frame would leave most of the struct holding the
         * PREVIOUS tick's data while looking like a fresh update, and a long
         * one would be a straight overrun. Equality, not >=.
         */
        if (req.body == NULL || req.body_len != sizeof c->game)
            return CLI_EV_NONE;

        /*
         * Drop frames from a room we are no longer in.
         *
         * The server pushes UPD_GAME at 20 Hz, so leaving mid-round leaves a
         * backlog queued on the socket - and the lobby menu blocks on input
         * without servicing it, so the backlog is still there when we next
         * open a screen. Accepting one flips us to CLI_PLAYING below, which
         * sends the wait screen straight into a game that ended for us, and
         * the client then bounces to the lobby while the server still has us
         * in the new room. Every JOIN after that is refused with 409 and there
         * is no way back.
         *
         * client_leave clears room_id immediately, so this catches the backlog
         * even though the server's own LEAVE acknowledgement is queued behind
         * it.
         */
        if (c->session.room_id == ROOM_NONE)
            return CLI_EV_NONE;

        memcpy(&c->game, req.body, sizeof c->game);
        c->have_game = true;
        c->frames_seen++;

        /* The only signal that the room started: the owner pressed START, the
         * server broadcast ADMIN_SEED, and frames began. Nothing else tells a
         * non-owner (client.h). */
        if (c->phase == CLI_WAITING || c->phase == CLI_CONNECTED)
            c->phase = CLI_PLAYING;
        if (c->game.game_over)
            c->phase = CLI_GAME_OVER;
        return CLI_EV_GAME;
    }

    if (strcmp(req.method, "UPD_SESSION") == 0)
    {
        /*
         * The lobby's only acknowledgement. JOIN, LEAVE and START have no
         * responses of their own, so this push is what tells us the room id we
         * were actually given, our player id, and whether we own the room -
         * replacing every value the UI would otherwise have to infer.
         */
        if (req.body == NULL || req.body_len != sizeof c->session)
            return CLI_EV_NONE;

        memcpy(&c->session, req.body, sizeof c->session);
        c->have_session = true;

        switch (c->session.phase)
        {
        case SESSION_WAITING:
            c->phase = CLI_WAITING;
            break;
        case SESSION_PLAYING:
            c->phase = CLI_PLAYING;
            break;
        case SESSION_GAME_OVER:
            c->phase = CLI_GAME_OVER;
            break;
        case SESSION_IDLE:
            c->phase = CLI_CONNECTED;
            break;
        default:
            break;
        }
        return CLI_EV_SESSION;
    }

    if (strcmp(req.method, "UPD_RESULT") == 0)
    {
        /* Round over. The body is the winning player_id as an int32. */
        int32_t winner;
        if (req.body == NULL || req.body_len != sizeof winner)
            return CLI_EV_NONE;
        memcpy(&winner, req.body, sizeof winner);
        c->last_winner = (int)winner;
        return CLI_EV_RESULT;
    }

    return CLI_EV_NONE; /* unknown method: not ours to judge */
}

ClientEvent client_service(Client *c)
{
    /* Captured before this call's own frame is processed, so it answers
     * "was the LAST client_service() call's event a counted auth 401" -
     * exactly the fact a cap-exhaustion POLLHUP needs and cannot carry
     * itself (#61). Cleared unconditionally: it is good for one call only. */
    bool possible_cap = c->auth_reply_was_401;
    c->auth_reply_was_401 = false;

    ClientEvent ev = c->mock ? mock_service(c) : net_service(c);

    if (ev == CLI_EV_AUTH_REPLY)
        ev = fold_auth_reply(c);

    if (ev == CLI_EV_DISCONNECT)
    {
        c->reconnect_ok = possible_cap;
        clear_auth(c); /* "no connection implies zero" (#57), exit edge */
    }

    return ev;
}

const char *client_phase_str(ClientPhase p)
{
    switch (p)
    {
    case CLI_DISCONNECTED:
        return "disconnected";
    case CLI_CONNECTED:
        return "lobby";
    case CLI_WAITING:
        return "waiting";
    case CLI_PLAYING:
        return "playing";
    case CLI_GAME_OVER:
        return "game over";
    }
    return "?";
}
