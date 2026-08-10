/*
 * test_authbudget.c - the attempt rule itself (#56, #57, #61).
 *
 * Replaces test_authcount.c, which pinned the same rule but reached it through
 * tetrisu's mock backend. The mock is gone, and the rule did not live in it:
 * libtetrisutil/authbudget.c is where "a response counts if and only if it means
 * the credentials were wrong" is actually written, and it is pure - no socket,
 * no fd, no clock - so it can be driven directly.
 *
 * docs/libtetrisauth.md says the rule is implemented twice and tabulates a
 * Server column and a Client column. tests/integration/test_auth.c pins the server's
 * enforcement; this pins the shared predicate and its bookkeeping, which is
 * what both columns now call.
 *
 * Not covered here, and deliberately: the client's *reaction* to a hangup
 * arriving behind a counted 401 (net.c:418-429 turning
 * auth_budget_hangup_is_cap into c->reconnect_ok). That spans the poll path, so
 * it needs a live server - tests/unit/test_client.c is where it belongs. The bit
 * this file checks is the one that decision reads.
 */

#include <stdio.h>
#include "test_output.h"

#include "libtetrisutil/authbudget.h"

static int g_failed;
static int g_cases_failed;

static void check(int cond, const char *what)
{
    if (!cond)
    {
        test_output_failure_detail(what, __FILE__, __LINE__);
        g_failed++;
    }
}

/*
 * "A response counts if and only if it means the credentials were wrong."
 *
 * The table IS the rule, so it is written once rather than as six cases: a
 * future status landing in the wrong column is a diff on one line.
 *
 * 400, 409 and 500 do not count. A 400 is a bug in our own client, which knows
 * the allowlist too; REGISTER can return 409 and nothing else, so it is
 * uncapped by construction rather than by an exemption.
 */
static void test_which_statuses_count(void)
{
    static const struct
    {
        int status;
        auth_verdict_t verdict;
        int counted;
        const char *what;
    } cases[] = {
        {401, AUTH_VERDICT_COUNTED, 1, "401 wrong password counts"},
        {404, AUTH_VERDICT_COUNTED, 1, "404 no such user counts"},
        {409, AUTH_VERDICT_REFUSED, 0, "409 duplicate does not count"},
        {400, AUTH_VERDICT_REFUSED, 0, "400 bad request does not count"},
        {500, AUTH_VERDICT_REFUSED, 0, "500 unreachable does not count"},
        {200, AUTH_VERDICT_OK, 0, "200 success does not count"},
    };

    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++)
    {
        auth_budget_t b;
        auth_budget_reset(&b);

        check(auth_budget_reply(&b, cases[i].status) == cases[i].verdict,
              cases[i].what);
        check(auth_budget_failures(&b) == cases[i].counted, cases[i].what);
    }
}

/* Every 2xx resolves the exchange, not just the 200 the happy path sends. */
static void test_the_whole_2xx_range_is_success(void)
{

    static const int ok[] = {200, 201, 204, 299};
    for (size_t i = 0; i < sizeof ok / sizeof ok[0]; i++)
    {
        auth_budget_t b;
        auth_budget_reset(&b);
        check(auth_budget_reply(&b, ok[i]) == AUTH_VERDICT_OK, "2xx is OK");
        check(auth_budget_failures(&b) == 0, "and does not count");
    }

    /* The boundaries, since the check is a range and not a prefix test. */
    auth_budget_t b;
    auth_budget_reset(&b);
    check(auth_budget_reply(&b, 199) != AUTH_VERDICT_OK, "199 is not success");
    check(auth_budget_reply(&b, 300) != AUTH_VERDICT_OK, "300 is not success");
}

/*
 * #61's exact split, and why it is exact rather than heuristic.
 *
 * The server only shutdown()s behind a wrong-password 401, never behind a
 * no-such-user 404, so this bit is the one thing that can tell a
 * cap-exhaustion hangup from a dead route. A 404 arming it would offer the
 * user a reconnect after every disconnect that happened to follow one.
 */
static void test_only_401_arms_the_reconnect_bit(void)
{
    auth_budget_t b;

    auth_budget_reset(&b);
    auth_budget_reply(&b, 401);
    check(b.armed, "a 401 arms it");

    auth_budget_reset(&b);
    auth_budget_reply(&b, 404);
    check(!b.armed, "a 404 does not arm it, though it counts");

    auth_budget_reset(&b);
    auth_budget_reply(&b, 409);
    check(!b.armed, "a 409 does not arm it");

    auth_budget_reset(&b);
    auth_budget_reply(&b, 200);
    check(!b.armed, "nor does a success");
}

/*
 * The arming is one-shot, and it describes the IMMEDIATELY preceding response.
 *
 * Without both properties a 401 followed by any later disconnect would read as
 * cap exhaustion.
 */
static void test_the_reconnect_bit_is_one_shot(void)
{
    auth_budget_t b;

    auth_budget_reset(&b);
    auth_budget_reply(&b, 401);
    check(auth_budget_hangup_is_cap(&b), "the first question sees it");
    check(!auth_budget_hangup_is_cap(&b), "the second does not");

    /* A later reply clears it even when that reply never arms it - otherwise
     * a stale arming outlives the response it was about. */
    auth_budget_reset(&b);
    auth_budget_reply(&b, 401);
    auth_budget_reply(&b, 404);
    check(!auth_budget_hangup_is_cap(&b),
          "a later reply clears a stale arming");

    auth_budget_reset(&b);
    auth_budget_reply(&b, 401);
    auth_budget_reply(&b, 200);
    check(!auth_budget_hangup_is_cap(&b), "a success clears it too");

    auth_budget_reset(&b);
    check(!auth_budget_hangup_is_cap(&b), "a fresh budget is never armed");
}

/*
 * The counter is cumulative for the life of the connection, and nothing resets
 * it - not a success, not a different method. Only auth_budget_reset does,
 * and that is called when a connection opens.
 *
 * "Reset on any success" reads to a script as four wrong logins, one GUEST,
 * four more, forever.
 */
static void test_the_count_is_cumulative(void)
{
    auth_budget_t b;

    auth_budget_reset(&b);
    check(auth_budget_failures(&b) == 0, "a fresh budget starts at zero");

    auth_budget_reply(&b, 401);
    auth_budget_reply(&b, 401);
    check(auth_budget_failures(&b) == 2, "two refusals accumulate");

    auth_budget_reply(&b, 200);
    check(auth_budget_failures(&b) == 2, "a success does not forgive them");

    auth_budget_reply(&b, 404);
    check(auth_budget_failures(&b) == 3, "a different counted status adds on");

    auth_budget_reply(&b, 409);
    check(auth_budget_failures(&b) == 3, "an uncounted one does not");

    auth_budget_reset(&b);
    check(auth_budget_failures(&b) == 0,
          "reset clears it (the connection edge)");
    check(!b.armed, "and disarms it");
}

/*
 * Exhaustion is a comparison against a cap the budget does not store. The
 * client holds no copy of auth_max_attempts, so there is no number an
 * operator's rc edit can make false.
 */
static void test_exhaustion_is_measured_against_a_caller_supplied_cap(void)
{
    auth_budget_t b;

    auth_budget_reset(&b);
    check(!auth_budget_exhausted(&b, 3), "zero failures is not exhausted");

    auth_budget_reply(&b, 401);
    auth_budget_reply(&b, 401);
    check(!auth_budget_exhausted(&b, 3), "two of three is not exhausted");

    auth_budget_reply(&b, 401);
    check(auth_budget_exhausted(&b, 3), "three of three is");
    check(auth_budget_exhausted(&b, 2), "and so is anything past the cap");

    /* Uncounted refusals must not push a connection over the cap. */
    auth_budget_reset(&b);
    for (int i = 0; i < 10; i++)
        auth_budget_reply(&b, 409);
    check(!auth_budget_exhausted(&b, 3), "ten 409s never exhaust the budget");
}

/* reset() takes NULL because callers zero-initialise or call it blindly. */
static void test_reset_tolerates_null(void)
{
    auth_budget_reset(NULL);
    check(1, "did not crash");
}

static void run(const char *name, void (*fn)(void))
{
    int failed_before = g_failed;
    fn();
    if (g_failed == failed_before)
        test_output_pass(name);
    else
    {
        g_cases_failed++;
        test_output_fail(name);
    }
}

int main(void)
{
    test_output_begin("test_authbudget");

    run("which statuses count", test_which_statuses_count);
    run("any 2xx is success", test_the_whole_2xx_range_is_success);
    run("only a 401 arms the reconnect bit",
        test_only_401_arms_the_reconnect_bit);
    run("the reconnect bit is one shot", test_the_reconnect_bit_is_one_shot);
    run("the count is cumulative", test_the_count_is_cumulative);
    run("exhaustion uses the caller-supplied cap",
        test_exhaustion_is_measured_against_a_caller_supplied_cap);
    run("reset tolerates NULL", test_reset_tolerates_null);

    test_output_summary(7, g_cases_failed, 0);
    return g_failed == 0 ? 0 : 1;
}
