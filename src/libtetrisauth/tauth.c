/*
 * tauth.c - the entry point session.c calls. STUB.
 *
 * Phase 4e (#55). Nothing here is implemented; these definitions exist so the
 * library archives, the session binary links, and no later session has to
 * touch the Makefile.
 *
 * The contract, the invariants and the rejected alternatives are in
 * include/libtetrisauth/tetrisauth.h. Read it before writing a line here; it
 * is the deliverable this file implements, not a summary of it.
 *
 * Three things this file owns that are easy to lose:
 *   - the file-static block (display name, guest flag, attempt counter, and
 *     the session_t* that tauth_offer() needs), which never resets and gains
 *     no member describing whether a dependency is reachable;
 *   - both scrubs, including the reply-side serialize buffer carrying the
 *     200's JWT (#59);
 *   - the rc_load() on first call, never in the caller's startup.
 */

#include "libtetrisauth/tetrisauth.h"

int tauth_login(session_t *sh)
{
    (void)sh;
    return TAUTH_DROP; /* stub: refuse rather than seat an unidentified client */
}

bool tauth_offer(const htttp_request_t *req, const SessionState *st)
{
    (void)req;
    (void)st;
    return false; /* stub: consumed nothing, so dispatch carries on */
}

void tauth_name(char *dst, size_t cap)
{
    /* Empty is the guest answer, and room.c's "Player %d" fallback makes it
     * the safe answer for a stub too. */
    if (cap > 0)
        dst[0] = '\0';
}
