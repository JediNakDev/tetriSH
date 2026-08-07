/**
 * @file mock.c
 * @brief Fake backend so the UI can be built and demoed without a server.
 *
 * Runs the real rules engine on a real clock. mock_service() advances
 * libtetrisbrain one tick per 50 ms, exactly as tetrisd's session.c does, and
 * reports CLI_EV_GAME - so every screen sees the same event stream and the same
 * GameState layout it will see in production. A mock that returned canned
 * numbers would let the UI compile against a shape the server never sends.
 *
 * Author: Phatsakorn Ukanchanakitti
 */

#include <string.h>
#include <time.h>

#include "tetrisu/mock.h"
#include "libtetrisbrain/tetrisbrain.h"
#include "tetrisd/adminmsg.h"   /* REJECT_* - the same status codes the wire uses */

/* Same cadence as the server (session.c TICK_HZ), so the mock exercises the UI
 * at the real frame rate rather than a comfortable one. */
#define MOCK_TICK_MS 50

#define SLOW_START_MS 3000
#define NOT_OWNER_MS 5000
#define DISCONNECT_MS 4000

/* ~ #44's real ~2s database deadline, so MOCK_DBDOWN's "checking..." state is
 * actually seen rather than resolving before a frame is drawn. */
#define DBDOWN_DELAY_MS 2000

/* MOCK_CAPDROP's "second LOGIN" cue. Deliberately not a mirror of
 * auth_max_attempts - #57 deleted the client's copy of that key on purpose,
 * and this must not smuggle it back. A demo timing, same family as
 * NOT_OWNER_MS: chosen small so the drop is two keystrokes away. */
#define CAPDROP_LOGINS_BEFORE_DROP 2

static MockScenario g_scenario = MOCK_NORMAL;

/* A refusal the backend owes the caller, delivered on the next mock_service()
 * so it arrives as an event rather than as a return value from the send call -
 * which is how the real client receives it from the wire. */
static int g_pending_reject = 0;

/* --- auth mocking (#62) ---------------------------------------------------
 *
 * A reply (or a faked drop) mock_auth() owes the caller, delivered on a
 * later mock_service() once g_auth_due arrives - never synchronously, so the
 * auth screens' poll-shaped wait is exercised under --mock exactly as it
 * will be against a real server.
 */
static bool g_auth_pending; /* a reply/drop is owed                       */
static bool g_auth_drop;    /* deliver CLI_EV_DISCONNECT, not a status    */
static int  g_auth_status;  /* the status to deliver, when !g_auth_drop   */
static long g_auth_due;     /* now_ms() at which it becomes deliverable   */
static int  g_capdrop_logins; /* LOGIN attempts this connection has made,
                               * under MOCK_CAPDROP only - a scenario cue,
                               * not a mirror of the server's counter      */

/* Wall clock in ms. CLOCK_MONOTONIC so that changing the system time mid-demo
 * cannot make the game appear to freeze or fast-forward. */
static long now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}

static long g_next_tick;  /* when to advance the brain    */
static long g_auto_start; /* when to start on our own, 0 = never */
static long g_die_at;     /* when to fake a disconnect, 0 = never */

void mock_set_scenario(MockScenario s)
{
    g_scenario = s;
}

void client_mock_init(Client *c)
{
    memset(c, 0, sizeof *c);
    c->mock = true;
    c->fd = -1; /* poll() ignores negative fds - see client.h */
    c->phase = CLI_CONNECTED;
    c->last_winner = -1;
    g_next_tick = g_auto_start = g_die_at = 0;
    g_auth_pending = false;
    g_auth_drop = false;
    g_auth_status = 0;
    g_auth_due = 0;
    g_capdrop_logins = 0;
    /* g_scenario is untouched: it is fixed for the process's whole lifetime
     * by argv (#62), including across a mock reconnect (#61). */
}

int mock_auth(Client *c, AuthMethod m)
{
    (void)c;
    long now = now_ms();
    int status = 200;
    long delay = 0;
    bool drop = false;

    switch (g_scenario)
    {
    case MOCK_BADPASS:
        if (m == AUTH_LOGIN)
            status = 401;
        break;
    case MOCK_NOUSER:
        if (m == AUTH_LOGIN)
            status = 404;
        break;
    case MOCK_TAKEN:
        if (m == AUTH_REGISTER)
            status = 409;
        break;
    case MOCK_DBDOWN:
        /* GUEST opens no database connection at all (#52 Invariant A), so
         * unlike LOGIN/REGISTER it is not delayed and cannot fail. */
        if (m != AUTH_GUEST)
        {
            status = 500;
            delay = DBDOWN_DELAY_MS;
        }
        break;
    case MOCK_CONFLICT:
        status = 409;
        break;
    case MOCK_CAPDROP:
        if (m == AUTH_LOGIN)
        {
            g_capdrop_logins++;
            if (g_capdrop_logins >= CAPDROP_LOGINS_BEFORE_DROP)
                drop = true;
            else
                status = 401;
        }
        break;
    case MOCK_NORMAL:
    case MOCK_SLOW_START:
    case MOCK_NOT_OWNER:
    case MOCK_DISCONNECT:
        break; /* every method 200s on the first attempt - #62 */
    }

    g_auth_pending = true;
    g_auth_drop = drop;
    g_auth_status = status;
    g_auth_due = now + delay;
    return 0;
}

int mock_join(Client *c, uint8_t room_id)
{
    c->room_req = room_id;
    c->assume_owner = (room_id == 0);
    c->phase = CLI_WAITING;

    long now = now_ms();
    switch (g_scenario)
    {
    case MOCK_SLOW_START:
        g_auto_start = now + SLOW_START_MS;
        break;
    case MOCK_NOT_OWNER:
        /* Pretend somebody else owns the room: our START is ignored and
         * the game begins by itself. This is the case the real client
         * genuinely cannot distinguish, so it is worth being able to see. */
        c->assume_owner = false;
        g_auto_start = now + NOT_OWNER_MS;
        break;
    case MOCK_DISCONNECT:
        g_die_at = now + DISCONNECT_MS;
        break;
    case MOCK_NORMAL:
    case MOCK_BADPASS:
    case MOCK_NOUSER:
    case MOCK_TAKEN:
    case MOCK_DBDOWN:
    case MOCK_CONFLICT:
    case MOCK_CAPDROP:
        /* The six auth scenarios (#62) only script mock_auth()'s replies -
         * an auth scenario's job ends at the lobby, and every one of them
         * answers every method 200 on the first attempt, so a JOIN under
         * one of them behaves exactly like MOCK_NORMAL. */
        break;
    }
    return 0;
}

int mock_leave(Client *c)
{
    c->phase = CLI_CONNECTED;
    c->room_req = 0;
    c->assume_owner = false;
    c->have_game = false;
    g_auto_start = 0;
    return 0;
}

/* Begin a game: seed the brain and start the tick clock. */
static void mock_begin_game(Client *c)
{
    tetrisbrain_init(&c->game, (unsigned)now_ms());
    c->have_game = true;
    c->frames_seen = 0;
    c->phase = CLI_PLAYING;
    g_next_tick = now_ms() + MOCK_TICK_MS;
    g_auto_start = 0;
}

int mock_start(Client *c)
{
    if (c->phase != CLI_WAITING)
        return -1;
    /*
     * MOCK_NOT_OWNER models a non-owner pressing START. The server's
     * handle_start() refuses it with REJECT_NOT_OWNER (403), so queue that
     * refusal for the next mock_service() to deliver as CLI_EV_REJECT.
     *
     * This used to reproduce SILENCE, back when handle_start just returned
     * early and told the player nothing. It does not any more, and a mock that
     * models the old behaviour is worse than no mock: it makes a fixed bug
     * look unfixed and hides the real path from every --mock run.
     */
    if (g_scenario == MOCK_NOT_OWNER)
    {
        g_pending_reject = REJECT_NOT_OWNER;
        return 0;
    }
    mock_begin_game(c);
    return 0;
}

ClientEvent mock_service(Client *c)
{
    long now = now_ms();

    /* Refusals first: they answer a command the player just sent, so making
     * them wait behind a gravity tick would misrepresent the ordering. */
    if (g_pending_reject != 0)
    {
        c->last_reject = g_pending_reject;
        g_pending_reject = 0;
        return CLI_EV_REJECT;
    }

    if (g_auth_pending && now >= g_auth_due)
    {
        g_auth_pending = false;
        if (g_auth_drop)
        {
            c->phase = CLI_DISCONNECTED;
            return CLI_EV_DISCONNECT;
        }
        c->last_reject = g_auth_status;
        /* Folded by client_service()'s fold_auth_reply(), same as the real
         * backend's response arm - mock.c never compares against 401 or
         * consults the budget itself (#62). */
        return CLI_EV_AUTH_REPLY;
    }

    if (g_die_at != 0 && now >= g_die_at)
    {
        g_die_at = 0;
        c->phase = CLI_DISCONNECTED;
        return CLI_EV_DISCONNECT;
    }

    /* Somebody else started the room. */
    if (g_auto_start != 0 && now >= g_auto_start && c->phase == CLI_WAITING)
    {
        mock_begin_game(c);
        return CLI_EV_GAME;
    }

    if (c->phase == CLI_PLAYING && now >= g_next_tick)
    {
        g_next_tick += MOCK_TICK_MS;
        tetrisbrain_tick(&c->game);
        c->frames_seen++;
        if (tetrisbrain_game_over(&c->game))
            c->phase = CLI_GAME_OVER;
        return CLI_EV_GAME;
    }

    return CLI_EV_NONE;
}

int mock_next_timeout_ms(const Client *c)
{
    long now = now_ms();
    long next = 0;

    /* A queued refusal answers a keypress the player just made, so ask to be
     * serviced at once rather than after the next tick or timer. */
    if (g_pending_reject != 0)
        return 0;

    if (g_auth_pending)
    {
        long d = g_auth_due - now;
        return d < 0 ? 0 : (int)d;
    }

    if (c->phase == CLI_PLAYING)
        next = g_next_tick;
    else if (g_auto_start != 0)
        next = g_auto_start;
    if (g_die_at != 0 && (next == 0 || g_die_at < next))
        next = g_die_at;

    if (next == 0)
        return -1; /* nothing pending: block until a key */
    long d = next - now;
    return d < 0 ? 0 : (int)d;
}
