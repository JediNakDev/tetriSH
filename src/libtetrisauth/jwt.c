/*
 * jwt.c - JWT/HS256 mint and verify. STUB.
 *
 * Phase 4a (#53). Contract in include/libtetrisauth/jwt.h.
 *
 * THIS FILE MUST NOT INCLUDE ANYTHING FROM libtetrissh, libhtttp, libcommon OR
 * libtetrisdb. Its only reason to exist as a separate pair is that it can be
 * copied into another tree and compile there against <openssl/hmac.h> and
 * <openssl/crypto.h> alone. bin/test_jwt links -lcrypto only, so breaking that
 * rule is a build failure rather than a review comment - which is the point.
 *
 * base64url and the JSON scanner are statics in here, not a second file pair.
 *
 * Two mistakes in this file leave the tests green, which is why it is the one
 * stub worth reading the header twice for:
 *   - reading a claim before the CRYPTO_memcmp;
 *   - signing over a re-encoding rather than the received bytes.
 * The header explains how the function's shape is supposed to make both of
 * those visible edits rather than accidents. Keep that shape.
 */

#include <string.h>

#include "libtetrisauth/jwt.h"

int jwt_mint(char *out, size_t out_len, const jwt_claims_t *claims,
             const unsigned char *secret, size_t secret_len)
{
    (void)claims;
    if (out != NULL && out_len > 0)
        out[0] = '\0';
    if (secret == NULL || secret_len < JWT_SECRET_MIN_LEN)
        return -1;
    return -1; /* stub: never produce a token that cannot be verified */
}

jwt_result_t jwt_verify(const char *token,
                        const unsigned char *secret, size_t secret_len,
                        time_t now, jwt_claims_t *out)
{
    (void)token;
    (void)secret;
    (void)secret_len;
    (void)now;
    if (out != NULL)
        memset(out, 0, sizeof *out);
    return JWT_E_MALFORMED; /* stub: accept nothing */
}
