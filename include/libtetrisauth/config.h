#ifndef LIBTETRISAUTH_CONFIG_H
#define LIBTETRISAUTH_CONFIG_H

/**
 * @file config.h
 * @brief The auth_ configuration contract.
 *
 * Kept out of tetrisauth.h so its settled three-function seam stays unchanged;
 * bin/tetrisdb is the second consumer and needs only the namespace validator,
 * not the login interface.
 */

#define TAUTH_DEFAULT_MAX_ATTEMPTS 5      /**< auth_max_attempts, 1..100. */
#define TAUTH_DEFAULT_TOKEN_TTL 604800    /**< auth_token_ttl, in seconds. */
#define TAUTH_DEFAULT_PBKDF2_ITERS 600000 /**< auth_pbkdf2_iters. */

/**
 * Validates .tetrishrc's three auth_ values, ignoring every other namespace.
 *
 * Called by bin/tetrisdb start and check, which is the one moment a bad value
 * in the shared file can be reported to a human. A missing file is not this
 * function's business - the caller probes for that.
 *
 * @returns 0, or -1 when an auth_ value is invalid (named on stderr).
 */
int tauth_rc_validate(void) __attribute__((warn_unused_result));

#endif /* LIBTETRISAUTH_CONFIG_H */
