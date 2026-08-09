/**
 * @file authconf.c
 * @brief The five .tetrishrc values bin/session reads on the auth path.
 *
 * Phase 4e (#55), key set and behaviour from #60. Contract in tauth_priv.h,
 * tables in docs/libtetrisauth.md.
 *
 * Each key is asked for by name with rc_get() and parsed here, because what
 * a directive means - a count, a TTL, a socket path - is this reader's
 * business and not a shared table's.
 *
 * The session reader validates only the values it consumes. It does not reject
 * unknown keys because it cannot know the whole db_ namespace, and a warning
 * from a process already serving a client is noise nobody sees.
 * tauth_rc_validate() is the separate operator-facing adapter used by
 * bin/tetrisdb start: it checks the three auth_ values while a human is
 * watching, and says so on stderr rather than into the log.
 *
 * The one thing worth reading twice is the freeze rule, because it looks like
 * caching and is its opposite. A SUCCESS is frozen, so a running session never
 * sees its attempt cap change underneath it. A FAILURE is not remembered at
 * all, so an operator who creates the file repairs every live session on its
 * next LOGIN with no restart of anything - the same rule #58 gives the JWT
 * secret and #52 gives runner reachability, and for the same reason: a
 * remembered failure is a degradation that never recovers.
 */

#include <limits.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>

#include "libtetrisutil/logmsg.h"
#include "libtetrisutil/rc.h"
#include "libtetrisauth/config.h"
#include "libtetrisdb/socket/conf.h"

#include "tauth_priv.h"

/* The two db_ values are libtetrisdb/socket/conf.h's. bin/tetrisdb owns that
 * namespace and validates it; this reader is the consumer, and taking the
 * default and the bounds from the owner is what stops the launcher and the
 * login path disagreeing about them when an operator omits a key. */

static auth_conf_t g_conf = {
    .max_attempts = TAUTH_DEFAULT_MAX_ATTEMPTS,
    .token_ttl = TAUTH_DEFAULT_TOKEN_TTL,
    .pbkdf2_iters = TAUTH_DEFAULT_PBKDF2_ITERS,
    .db_timeout_ms = TDB_DEFAULT_TIMEOUT_MS,
    .db_sock = TDB_DEFAULT_IPC,
};

/* Set by the first load that produced usable values, and never cleared. */
static int g_frozen;

/*
 * The three keys libtetrisauth owns, with the ranges #60 settled.
 *
 * auth_pbkdf2_iters has no floor beyond 1, deliberately: any floor low enough
 * for the test suite's four-process sweep to run in under a second stops
 * nobody in production (#60 decision 8). Called by both loaders below; an
 * absent key writes the default the call carries, so nothing is seeded and
 * then overwritten.
 *
 * @returns NULL when every value is usable, or the first key that is not.
 */
static const char *take_auth_keys(auth_conf_t *dst)
{
    if (rc_get_int("auth_max_attempts", TAUTH_DEFAULT_MAX_ATTEMPTS, 1, 100,
                   &dst->max_attempts) == RC_VALUE_INVALID)
        return "auth_max_attempts";
    if (rc_get_int("auth_token_ttl", TAUTH_DEFAULT_TOKEN_TTL, 60, 31536000,
                   &dst->token_ttl) == RC_VALUE_INVALID)
        return "auth_token_ttl";
    if (rc_get_int("auth_pbkdf2_iters", TAUTH_DEFAULT_PBKDF2_ITERS, 1, 10000000,
                   &dst->pbkdf2_iters) == RC_VALUE_INVALID)
        return "auth_pbkdf2_iters";
    return NULL;
}

int tauth_rc_validate(void)
{
    log_send(LOG_DEBUG, "validating authentication configuration file=%s",
             RC_PATH);
    auth_conf_t scratch = g_conf;

    const char *bad = take_auth_keys(&scratch);
    if (bad != NULL)
    {
        fprintf(stderr, "tetrisdb: %s: invalid directive '%s'\n", RC_PATH, bad);
        (void)log_send(LOG_INFO,
                       "operation=tauth_rc_validate phase=complete status=-1");
        return -1;
    }
    (void)log_send(LOG_INFO,
                   "operation=tauth_rc_validate phase=complete status=0");
    return 0;
}

const auth_conf_t *auth_conf(void)
{
    return &g_conf;
}

int auth_conf_load(void)
{
    if (g_frozen)
        return 0;

    auth_conf_t scratch = g_conf;

    /* No file at all is the one case defaults must not paper over: an operator
     * who has not written the file has not chosen an attempt cap or a runner to
     * authenticate against, and guessing on their behalf is worse than
     * refusing. GUEST is unaffected, which is what makes refusing acceptable
     * (#60). */
    char probe[PATH_MAX];
    if (rc_get("db_ipc", NULL, probe, sizeof probe) == RC_NO_FILE)
    {
        log_send(
            LOG_DEBUG,
            "auth: %s could not be read; LOGIN and REGISTER will answer 500 "
            "and the attempt counter runs on %d. GUEST is unaffected",
            RC_PATH, g_conf.max_attempts);
        return -1;
    }

    /* The two db_ values are libtetrisdb's; this reader is their consumer, and
     * takes the bounds from the owner (socket/conf.h) so the launcher and the
     * login path cannot disagree about them. */
    const char *bad = take_auth_keys(&scratch);
    if (bad == NULL && rc_get_int("db_timeout", TDB_DEFAULT_TIMEOUT_MS,
                                  TDB_TIMEOUT_MIN_MS, TDB_TIMEOUT_MAX_MS,
                                  &scratch.db_timeout_ms) == RC_VALUE_INVALID)
        bad = "db_timeout";
    /* db_sock is MAX_IPC_PATH, so a value too long to bind is refused here as
     * "too long for out" rather than by a length rule of this file's own. */
    if (bad == NULL && rc_get("db_ipc", TDB_DEFAULT_IPC, scratch.db_sock,
                              sizeof scratch.db_sock) == RC_VALUE_INVALID)
        bad = "db_ipc";

    if (bad != NULL)
    {
        log_send(LOG_DEBUG,
                 "auth: %s: unusable value (%s); LOGIN and REGISTER answer "
                 "500 until it is corrected. GUEST is unaffected",
                 RC_PATH, bad);
        return -1;
    }

    g_conf = scratch;
    g_frozen = 1;

    /* The answer to "was the file actually found, and what is this box running
     * on" - one line, greppable, naming every resolved value rather than only
     * the ones that differ from a default (#60 decision 9). */
    log_send(LOG_INFO,
             "auth: %s: max_attempts=%d token_ttl=%d "
             "pbkdf2_iters=%d db_ipc=%s db_timeout=%d",
             RC_PATH, g_conf.max_attempts, g_conf.token_ttl,
             g_conf.pbkdf2_iters, g_conf.db_sock, g_conf.db_timeout_ms);
    return 0;
}
