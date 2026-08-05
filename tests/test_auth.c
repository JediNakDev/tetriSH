/* Tests for libtetrisauth's entry point. STUB - no cases yet.
 *
 * Phase 4 (#54). One file, three sections, split at #55's line rather than at
 * "unit vs integration", following tests/test_db.c's macro and driver shape:
 *
 *   A. No socket, no server   tauth_offer() and the pure logic behind it
 *   B. Socketpair, scripted peer   tauth_login()'s control flow
 *   C. Live SocketRunner   the queries themselves, skipped without a JVM
 *
 * Three things about this suite that are decisions, not omissions:
 *
 *   - ALMOST EVERY CASE IN A AND B FORKS. #55's file-statics never reset and
 *     the rc_load() happens on first call, so a case that wants a different
 *     auth_max_attempts or a fresh counter gets one by being a child process.
 *     That is the design being tested honestly: one process, one client. There
 *     is deliberately no tauth_reset_for_test().
 *   - NO CASE ASSERTS ON ELAPSED WALL-CLOCK TIME, including the two that exist
 *     to pin deadlines. Both assert a 500 under an alarm() watchdog, which
 *     distinguishes "returned with the right answer" from "hung" with no
 *     tolerance to tune.
 *   - TETRISH_REQUIRE_RUNNER=1 turns a skip into a failure, and CI sets it.
 *     The skip line names `java` and the jar separately, because they are
 *     different problems with different fixes and one message for both is why
 *     nobody noticed the database tests had never run on a push.
 *
 * The two load-bearing cases, so they are not written as ordinary coverage:
 * the four-process registration sweep over pre-fill counts 0..15 (a sweep,
 * because four children against an empty table pass on a build with the
 * semaphore deleted), and GUEST succeeding with the database provably absent.
 *
 * Full checklist: #54, plus #58's five secret-file cases.
 *
 * Run from the repo root: make test */
#include <stdio.h>

int main(void)
{
    printf("test_auth\n");
    printf("  (STUB: no cases yet - see #54's checklist)\n");
    printf("0 test(s), 0 failed\n");
    return 0;
}
