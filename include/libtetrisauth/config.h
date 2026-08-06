#ifndef LIBTETRISAUTH_CONFIG_H
#define LIBTETRISAUTH_CONFIG_H

/* The auth_ configuration contract. Kept out of tetrisauth.h so its settled
 * three-function seam remains unchanged; bin/tetrisdb is the second consumer
 * and needs only the namespace validator, not the login interface. */

#define TAUTH_DEFAULT_MAX_ATTEMPTS 5
#define TAUTH_DEFAULT_TOKEN_TTL 604800
#define TAUTH_DEFAULT_PBKDF2_ITERS 600000

/* Complete auth_ namespace, NULL-terminated. */
extern const char *const tauth_rc_keys[];

/* Validate auth_ directives in rc_path, ignoring every other namespace.
 * Returns rc_load()'s directive count, or -1 when the file is missing, an
 * auth_ value is invalid, or an unknown auth_ key is present. */
int tauth_rc_validate(const char *rc_path)
    __attribute__((warn_unused_result));

#endif /* LIBTETRISAUTH_CONFIG_H */
