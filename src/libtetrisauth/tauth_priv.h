#ifndef LIBTETRISAUTH_TAUTH_PRIV_H
#define LIBTETRISAUTH_TAUTH_PRIV_H

/*
 * tauth_priv.h - the entry point's own parts, split out of tauth.c.
 *
 * Beside its .c files and NOT in include/, for the reason
 * src/libtetrissh/common.h and the headers under jwt_helper/ are: nothing
 * outside this library may call any of it. include/libtetrisauth/tetrisauth.h
 * stays exactly #55's three functions, and #58 established that a second
 * consumer with a different job gets its own public header rather than
 * widening that one. This has no second consumer at all.
 *
 * The split is by what a reader is looking for, not by layer:
 *
 *   tauth.c       the seam. The file-static block, the recv/reply loop, the
 *                 method arms, both scrubs, the attempt counter.
 *   authconf.c    the .tetrishrc read: which keys, their ranges, and the
 *                 load-until-it-works rule.
 *   credential.c  the body split, #47's username allowlist and fold, the
 *                 password bounds, PBKDF2 and hex.
 *   account.c     the two database exchanges: the login projection and the
 *                 registration transaction under the semaphore.
 *
 * The line that matters is between the last two: credential.c is pure and
 * testable with nothing running, account.c needs a runner. #54's sections fall
 * on it.
 *
 * NONE OF THESE HOLD STATE ABOUT WHETHER A DEPENDENCY IS REACHABLE, and
 * authconf.c's frozen config is not an exception - it caches a SUCCESS, never
 * a failure, so an operator's fix reaches a live session on its next attempt.
 * See tetrisauth.h's block on why that rule has no exceptions here.
 */

#include <limits.h>
#include <stddef.h>
#include <stdint.h>

/* === authconf.c: the .tetrishrc values this library reads ================= */

/*
 * The five keys bin/session takes out of .tetrishrc. Three are
 * libtetrisauth's own and two are the launcher's, read here because the login
 * path is the other end of them - the full tables and their owners are in
 * docs/libtetrisauth.md.
 *
 * db_sock is the value as written. Relative paths use bin/session's working
 * directory, which dspawn2 preserves as the project root.
 */
typedef struct {
  int max_attempts;       /* auth_max_attempts,  1..100          */
  int token_ttl;          /* auth_token_ttl,     60..31536000 s  */
  int pbkdf2_iters;       /* auth_pbkdf2_iters,  1..10000000     */
  int db_timeout_ms;      /* db_timeout,         100..60000 ms   */
  char db_sock[PATH_MAX]; /* db_ipc, used as written             */
} auth_conf_t;

/*
 * The configuration in force. NEVER NULL: before any successful load it holds
 * the built-in defaults, which is what makes auth_max_attempts govern the
 * guest-reachable path even when the file could not be read at all.
 */
const auth_conf_t *auth_conf(void);

/*
 * Read the file if it has not been read successfully yet. Returns 0 if usable
 * values are in force, -1 if the file could not be found or read or carried a
 * value outside its range.
 *
 * Called at the top of the LOGIN and REGISTER arms and nowhere else, so GUEST
 * and gameplay are untouched by a missing config (#60 decision 3) and a guest
 * still reaches a playable game. On -1 the caller answers 500 and the defaults
 * stay in force, and the next attempt tries the file again - so creating or
 * fixing it repairs live sessions with no restart, exactly as chmod does for
 * the JWT secret. Once a load succeeds the values FREEZE: a running session
 * never sees its attempt cap or its iteration count change underneath it.
 */
int auth_conf_load(void);

/* === credential.c: the body, the username rules, the hash ================ */

/*
 * The two fields of a LOGIN or REGISTER body, as pointers INTO the received
 * frame. Nothing is copied and nothing is NUL-terminated, which is what lets
 * one explicit scrub of the frame cover the plaintext (#48 decision 7).
 */
typedef struct {
  const char *user;
  size_t user_len;
  const char *pass;
  size_t pass_len;
} cred_t;

/* Split at the FIRST LF. Returns 0, or -1 when there is no body, no LF, or an
 * empty field - all of which are 400. Splitting at the first LF is what leaves
 * the password charset completely unconstrained. */
int cred_split(const uint8_t *body, uint32_t body_len, cred_t *out);

/*
 * Validate the username against #47's allowlist and length, folding it to
 * lowercase into dst. Returns 0, or -1 for anything outside [A-Za-z0-9_-] or
 * outside 1..15 characters, which is 400.
 *
 * cap must be MAX_PLAYER_NAME. There is deliberately no truncation: two
 * players could truncate to the same roster name, so an over-long name is
 * refused at REGISTER rather than silently renamed here.
 */
int cred_name(const cred_t *c, char *dst, size_t cap);

/* #47 decision 8's 8..128 bytes, enforced at REGISTER ONLY. LOGIN hashes
 * whatever it is handed, because rejecting a short password there would make
 * every existing account unloggable the day the minimum is raised. */
int cred_password_ok_for_register(const cred_t *c);

/*
 * PBKDF2-HMAC-SHA256 of the password against a hex salt, written to out_hex as
 * 64 lowercase hex characters plus a NUL. Returns 0, or -1 on a malformed
 * salt, an iteration count below 1, or a buffer too small.
 *
 * iters is a parameter rather than a constant because it comes from the ROW on
 * login and from the rc file on registration, and those are different numbers
 * the day the count is raised. That is the whole reason #47 gave the table an
 * iters column.
 */
int cred_hash(const cred_t *c, const char *salt_hex, size_t salt_hex_len,
              int iters, char *out_hex, size_t cap);

/* 16 random bytes as 32 lowercase hex characters plus a NUL. Returns 0 or -1.
 * cap must be at least 33. */
int cred_new_salt(char *out_hex, size_t cap);

/* === account.c: the database ============================================= */

/*
 * What the database said about one credential pair.
 *
 * ACCT_UNAVAILABLE is every way the exchange can fail to produce an answer -
 * no socket, refused connect, expired deadline, a reply that is not a table -
 * because they are one thing to the client ("the account service is
 * unreachable") and it answers all of them with 500 and a guest fallback.
 */
typedef enum {
  ACCT_OK = 0,
  ACCT_NO_USER,     /* LOGIN: no row with that name              -> 404 */
  ACCT_BAD_PASSWORD,/* LOGIN: row found, digest mismatch         -> 401 */
  ACCT_TAKEN,       /* REGISTER: the name is already registered  -> 409 */
  ACCT_UNAVAILABLE  /* no answer within the deadline             -> 500 */
} acct_status_t;

/*
 * Look up name and verify the password against the stored digest at the
 * iteration count THAT ROW was written at. On ACCT_OK writes the user id.
 *
 * Returns ACCT_NO_USER without hashing anything: #47 decision 13 made 404 and
 * 401 distinguishable, so the dummy hash that used to hide a miss behind equal
 * latency is not built. The early return is deliberate and the timing split is
 * the intended behaviour, not a leak to fix.
 */
acct_status_t account_login(const char *name, const cred_t *c, long long *id);

/*
 * Register name, serialized against every other session process by the named
 * semaphore. On ACCT_OK writes the new user id.
 *
 * PBKDF2 runs BEFORE the semaphore is taken, so 65 ms of hashing is not held
 * against everybody else's turn, and the database deadline covers only the
 * exchange.
 */
acct_status_t account_register(const char *name, const cred_t *c,
                               long long *id);

#endif /* LIBTETRISAUTH_TAUTH_PRIV_H */
