/*
 * test_authcount.c - the CLIENT half of the attempt rule (#56, #57, #61).
 *
 * docs/libtetrisauth.md says the rule is "implemented twice", tabulates a
 * Server column and a Client column, and its "What has no test, and why"
 * section does not name this half - so a green suite was claiming coverage
 * that did not exist. tests/test_auth.c pins the server's counter; this pins
 * the client's, and the two files are deliberately separate because the whole
 * point of #57 is that the two implementations have DIFFERENT shapes: one
 * process is one connection on the server and is not on the client.
 *
 * Everything here runs through the mock backend (#62), so there is no server,
 * no socket, no terminal and no screen: client_service() is the only thing
 * that interprets a status, and driving it is enough to exercise the whole
 * rule. #62 keeps SCREENS out of `make test`; net.c is not a screen.
 *
 * The scenarios are situations, never scripted numbers - MOCK_BADPASS is "a
 * wrong password", and whether that produces a 401 is #47's answer, checked
 * here rather than asserted twice.
 */

#include <stdio.h>
#include <unistd.h>

#include "libcommon/authbudget.h"
#include "tetrisu/client.h"
#include "tetrisu/mock.h"

static int g_failed;

static void check(int cond, const char *what) {
    if (!cond) {
        printf("    FAIL %s\n", what);
        g_failed++;
    }
}

/*
 * Drive the mock until it answers whatever is in flight.
 *
 * Deliberately a poll-shaped pump rather than a blocking read: a mock backend
 * has no fd to block on (#62), which is the same reason the real auth screens
 * wait the way they do. Bounded so a rule that stops answering fails the suite
 * instead of hanging it.
 */
static ClientEvent pump(Client *c) {
    for (int i = 0; i < 400; i++) {
        int ms = mock_next_timeout_ms(c);
        if (ms > 0)
            usleep((useconds_t)(ms > 25 ? 25 : ms) * 1000);

        ClientEvent ev = client_service(c);
        if (ev != CLI_EV_NONE)
            return ev;
    }
    return CLI_EV_NONE;
}

/* One auth round trip, from a fresh connection, returning the event. */
static ClientEvent one(Client *c, MockScenario s, AuthMethod m) {
    mock_set_scenario(s);
    client_mock_init(c);

    if (m == AUTH_LOGIN)
        client_login(c, "alice", "hunter2hunter2");
    else if (m == AUTH_REGISTER)
        client_register(c, "alice", "hunter2hunter2");
    else
        client_guest(c);

    return pump(c);
}

/*
 * "A response counts if and only if it means the credentials were wrong."
 *
 * The table IS the rule, so it is written once here rather than as five
 * separate cases: a future status that lands in the wrong column is a diff on
 * one line.
 */
static void test_which_statuses_count(void) {
    static const struct {
        MockScenario scenario;
        AuthMethod method;
        int status;
        int counts;
        const char *what;
    } cases[] = {
        {MOCK_BADPASS,  AUTH_LOGIN,    401, 1, "401 wrong password counts"},
        {MOCK_NOUSER,   AUTH_LOGIN,    404, 1, "404 no such user counts"},
        {MOCK_TAKEN,    AUTH_REGISTER, 409, 0, "409 duplicate does not count"},
        {MOCK_DBDOWN,   AUTH_LOGIN,    500, 0, "500 unreachable does not count"},
        {MOCK_NORMAL,   AUTH_LOGIN,    200, 0, "200 success does not count"},
    };
    static Client c; /* static: Client carries a 64 KiB rx buffer */

    printf("  which statuses count\n");
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        ClientEvent ev = one(&c, cases[i].scenario, cases[i].method);

        check(ev == (cases[i].status == 200 ? CLI_EV_AUTH_OK : CLI_EV_REJECT),
              cases[i].what);
        check(c.last_reject == cases[i].status, cases[i].what);
        check(auth_budget_failures(&c.auth) == cases[i].counts, cases[i].what);
        /* The method the status answered, so a screen can re-open on the
         * right field after client_service() has cleared auth_pending. */
        check(c.auth_reply == cases[i].method, cases[i].what);
        check(c.auth_pending == AUTH_NONE, cases[i].what);
    }
}

/*
 * #61's exact split, and the reason it is exact rather than heuristic.
 *
 * The server only shutdown()s behind a wrong-password 401, never behind a
 * no-such-user 404, so auth_reply_was_401 is the one bit that can tell a
 * cap-exhaustion hangup from a dead route. A 404 setting it would offer the
 * user a reconnect after every disconnect that happened to follow one.
 */
static void test_only_401_arms_the_reconnect_bit(void) {
    static Client c;

    printf("  only a 401 arms the reconnect bit\n");

    one(&c, MOCK_BADPASS, AUTH_LOGIN);
    check(c.auth.armed, "a 401 arms it");

    one(&c, MOCK_NOUSER, AUTH_LOGIN);
    check(!c.auth.armed, "a 404 does not arm it, though it counts");

    one(&c, MOCK_TAKEN, AUTH_REGISTER);
    check(!c.auth.armed, "a 409 does not arm it");
}

/* "Valid for exactly one client_service() call." Without that, a 401 followed
 * by any later disconnect would read as cap exhaustion. */
static void test_the_reconnect_bit_expires_after_one_call(void) {
    static Client c;

    printf("  the reconnect bit is good for exactly one call\n");

    one(&c, MOCK_BADPASS, AUTH_LOGIN);
    check(c.auth.armed, "armed by the 401");

    client_service(&c); /* nothing in flight; the bit is captured and cleared */
    check(!c.auth.armed, "cleared by the next call");
    check(!c.reconnect_ok, "and no disconnect means no reconnect offer");
}

/* Cap exhaustion: the mock's second LOGIN is a drop immediately behind a 401,
 * which is the shape the real server produces (#55's shutdown()). */
static void test_a_drop_behind_a_401_offers_a_reconnect(void) {
    static Client c;

    printf("  a drop behind a 401 offers a reconnect\n");

    mock_set_scenario(MOCK_CAPDROP);
    client_mock_init(&c);

    client_login(&c, "alice", "wrong");
    check(pump(&c) == CLI_EV_REJECT, "the first login is refused");
    check(auth_budget_failures(&c.auth) == 1, "and it counted");

    client_login(&c, "alice", "wrong");
    check(pump(&c) == CLI_EV_DISCONNECT, "the second login drops the link");
    check(c.reconnect_ok, "which is offered as a reconnect, not a dead route");
    /* "No connection implies the count is zero" (#57), on the exit edge. */
    check(auth_budget_failures(&c.auth) == 0, "and the count went with the connection");
    check(c.auth_pending == AUTH_NONE, "with nothing left in flight");
}

/*
 * The counter is cumulative for the life of the connection and nothing resets
 * it - not a success, not a different method, not leaving the screens.
 *
 * This is the half the server cannot check for us: on the server one process
 * IS one connection, so "file-static" and "per connection" are the same
 * statement. Here they are not, which is the whole reason #57 put the count on
 * Client instead of mirroring the server's shape.
 */
static void test_the_count_is_cumulative_and_connection_scoped(void) {
    static Client c;

    printf("  the count is cumulative, and dies with the connection\n");

    mock_set_scenario(MOCK_BADPASS);
    client_mock_init(&c);
    check(auth_budget_failures(&c.auth) == 0, "a fresh connection starts at zero");

    client_login(&c, "alice", "wrong");
    pump(&c);
    client_login(&c, "alice", "wrong");
    pump(&c);
    check(auth_budget_failures(&c.auth) == 2, "two refusals accumulate");

    /* MOCK_BADPASS answers GUEST with 200: a success in the middle must not
     * forgive the failures behind it, because the server does not forget
     * them either. */
    client_guest(&c);
    check(pump(&c) == CLI_EV_AUTH_OK, "guest succeeds under this scenario");
    check(auth_budget_failures(&c.auth) == 2, "a success does not reset the count");

    client_disconnect(&c);
    check(auth_budget_failures(&c.auth) == 0, "disconnect clears it (the exit edge)");

    client_mock_init(&c);
    check(auth_budget_failures(&c.auth) == 0, "and a new connection starts at zero again");
}

int main(void) {
    printf("test_authcount\n");

    test_which_statuses_count();
    test_only_401_arms_the_reconnect_bit();
    test_the_reconnect_bit_expires_after_one_call();
    test_a_drop_behind_a_401_offers_a_reconnect();
    test_the_count_is_cumulative_and_connection_scoped();

    printf("%s\n", g_failed == 0 ? "ok" : "FAILED");
    return g_failed == 0 ? 0 : 1;
}
