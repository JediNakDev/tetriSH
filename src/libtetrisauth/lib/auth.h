#ifndef LIBTETRISAUTH_AUTH_PRIV_H
#define LIBTETRISAUTH_AUTH_PRIV_H

/**
 * @fileauth.h
 * @brief The entry point's own parts, split out ofauth.c.
 *
 * Beside its .c files and NOT in include/, for the reason
 * src/libtetrissh/common.h is: nothing outside this library may call any of
 * it. auth.h stays exactly #55's three functions.
 *
 * The split is by what a reader is looking for, not by layer:
 *
 *  auth.c       the seam: the file-static block, the recv/reply loop, the
 *                 method arms, both scrubs, the attempt counter.
 *   authconf.c    the .tetrishrc read: which keys, their ranges, the
 *                 load-until-it-works rule.
 *   credential.c  the body split, the password bounds, PBKDF2 and hex.
 *   account.c     the two database exchanges: the login projection and the
 *                 registration transaction under the semaphore.
 *
 * The line that matters is between the last two: credential.c is pure and
 * testable with nothing running, account.c needs a runner, and #54's sections
 * fall on it.
 *
 * NONE OF THESE HOLD STATE ABOUT WHETHER A DEPENDENCY IS REACHABLE.
 * authconf.c's frozen config is not an exception: it caches a SUCCESS, never a
 * failure, so an operator's fix reaches a live session on its next attempt.
 */

#include <limits.h>

#include "libtetrisutil/limits.h"
#include <stddef.h>
#include <stdint.h>

/* === authconf.c: the .tetrishrc values this library reads ================= */

/**
 * The five keys bin/session takes out of .tetrishrc.
 *
 * Three are libtetrisauth's own and two are the launcher's, read here because
 * the login path is the other end of them. Full tables and their owners are in
 * docs/libtetrisauth.md.
 */
typedef struct
{
    int max_attempts;           /**< auth_max_attempts, 1..100. */
    int token_ttl;              /**< auth_token_ttl, 60..31536000 seconds. */
    int pbkdf2_iters;           /**< auth_pbkdf2_iters, 1..10000000. */
    int db_timeout_ms;          /**< db_timeout, in milliseconds. */
    char db_sock[MAX_IPC_PATH]; /**< db_ipc, used as written. */
} auth_conf_t;

/** The configuration in force. NEVER NULL: before any successful load it holds
 * the built-in defaults, which is what makes auth_max_attempts govern the
 * guest-reachable path even when the file could not be read at all. */
const auth_conf_t *auth_conf(void);

int auth_conf_load(void);

/* === credential.c: the body, the username rules, the hash ================ */

/** The two fields of a LOGIN or REGISTER body, as pointers INTO the received
 * frame. Nothing is copied and nothing is NUL-terminated, which is what lets
 * one explicit scrub of the frame cover the plaintext (#48 decision 7). */
typedef struct
{
    const char *user;
    size_t user_len;
    const char *pass;
    size_t pass_len;
} cred_t;

/* Splits a credential body at the FIRST \n. */
int cred_split(const uint8_t *body, uint32_t body_len, cred_t *out);

/* PBKDF2-HMAC-SHA256 of the password against a hex salt. */
int cred_hash(const cred_t *c, const char *salt_hex, size_t salt_hex_len,
              int iters, char *out_hex, size_t cap);

/** 16 random bytes as 32 lowercase hex characters plus a NUL. cap must be at
 * least 33. Returns 0 or -1. */
int cred_new_salt(char *out_hex, size_t cap);

/* === account.c: the database ============================================= */

typedef enum
{
    ACCT_OK = 0,
    ACCT_NO_USER,      /**< LOGIN: no row with that name. 404. */
    ACCT_BAD_PASSWORD, /**< LOGIN: row found, digest mismatch. 401. */
    ACCT_TAKEN,        /**< REGISTER: the name is already registered. 409. */
    ACCT_UNAVAILABLE   /**< No answer within the deadline. 500. */
} acct_status_t;

acct_status_t account_login(const char *name, const cred_t *c, long long *id);

acct_status_t account_register(const char *name, const cred_t *c,
                               long long *id);

#endif /* LIBTETRISAUTH_AUTH_PRIV_H */
