/*
 * secret.c - auth/jwt_secret: created by the launcher, read by a session. STUB.
 *
 * Phase 4d (#58). Contract in include/libtetrisauth/provision.h.
 *
 * A separate pair from tauth.c because two binaries need it: bin/tetrisdb
 * creates, bin/session reads. #55's file-statics are private to the entry
 * point by design, and this cannot be.
 *
 * It does not travel to the reuse project, which is why it is not in jwt.c.
 * The arrow points only inward, into jwt_mint()'s injected (pointer, length):
 * jwt.c never includes this header.
 *
 * NO O_CREAT ANYWHERE IN tauth_secret_load(). The retry was deleted rather
 * than written, because O_EXCL does not make create-and-fill atomic and a
 * creator that dies in that window leaves a zero-length file the length rule
 * then refuses forever. The header carries the full argument; do not helpfully
 * add creation back.
 *
 * No file-static and no cached failure, so chmod 0600 fixes live sessions on
 * their next attempt.
 */

#include <stddef.h>
#include <stdio.h>

#include "libtetrisauth/provision.h"

int tauth_secret_provision(const char *root, char *err, size_t errlen)
{
    (void)root;
    if (err != NULL && errlen > 0)
        snprintf(err, errlen, "tauth_secret_provision: not implemented");
    return -1; /* stub: refuse the start rather than pretend a key exists */
}

int tauth_secret_load(const char *root, unsigned char *out, size_t outlen)
{
    (void)root;
    (void)out;
    (void)outlen;
    return -1; /* stub: unusable secret, so LOGIN/REGISTER degrade to 500 */
}
