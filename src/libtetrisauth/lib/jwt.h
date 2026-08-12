#ifndef LIBTETRISAUTH_JWT_H
#define LIBTETRISAUTH_JWT_H

#include <stddef.h>
#include <time.h>

/** Longest token this can mint or accept, NUL included. The real maximum is
 * 185: header 36, payload 104 at a 15-character name and a 10-digit id,
 * signature 43, two dots. */
#define JWT_MAX_LEN 256
/** RFC 7518 3.2: a secret at least the hash output size. */
#define JWT_SECRET_MIN_LEN 32

typedef struct
{
    long long sub; /**< User id. */
    char name[16]; /**< 15 characters plus NUL, #47's cap. */
    long long iat; /**< Issued at; an input to jwt_mint(), not computed. */
    long long exp; /**< Expiry; likewise. */
} jwt_claims_t;

/**
 * Writes a NUL-terminated token to out.
 *
 * Called by the login path once credentials check out. The secret is
 * (pointer, length) and iat/exp are inputs, so this file reads no file and
 * never calls time(NULL) - which is what makes expiry testable without clock
 * mocking, and a hardcoded known-answer vector possible at all.
 *
 * The name is re-validated against #47's allowlist rather than trusted: the
 * emitter needs no escaper only because that allowlist holds, and widening it
 * later would otherwise silently produce malformed JSON here.
 *
 * @param out         Receives the token.
 * @param out_len     Capacity of out.
 * @param claims      Claims to mint.
 * @param secret      Signing key.
 * @param secret_len  Key length; at least JWT_SECRET_MIN_LEN.
 * @returns 0, or -1 on a name outside the allowlist, a short secret, or an out
 *          buffer too small.
 */
int jwt_mint(char *out, size_t out_len, const jwt_claims_t *claims,
             const unsigned char *secret, size_t secret_len);

/**
 * Why a token was rejected.
 *
 * The distinct codes exist for the test suite, the only consumer that will
 * exist in this repo: they let a test assert that a flipped byte in segment 3
 * comes back JWT_E_SIGNATURE rather than passing because it happened to be
 * reported as malformed.
 *
 * THESE MUST NEVER REACH A NETWORK PEER. In this repo they cannot, because
 * nothing here verifies a token; the reuse project inherits the warning where
 * it can be tripped over.
 */
typedef enum
{
    JWT_OK = 0,
    JWT_E_MALFORMED, /**< Not three segments, bad base64url, bad JSON shape. */
    JWT_E_SIGNATURE, /**< MAC mismatch, or a signature that is not 32 bytes. */
    JWT_E_ALG,    /**< alg absent, not "HS256", or an unknown header param. */
    JWT_E_CLAIMS, /**< A required claim missing or malformed. */
    JWT_E_EXPIRED
} jwt_result_t;

/**
 * Verifies a token and, on JWT_OK, fills *out.
 *
 * Exercised only by tests; see the file comment for the step order and what is
 * required.
 *
 * @param token       NUL-terminated token.
 * @param secret      Verifying key.
 * @param secret_len  Key length.
 * @param now         Compared against exp with zero leeway; `now >= exp`
 *                    rejects, per RFC 7519 s4.1.4's "on or after".
 * @param out         Zeroed on entry and on every failure.
 * @returns JWT_OK, or the reason for rejection.
 */
jwt_result_t jwt_verify(const char *token, const unsigned char *secret,
                        size_t secret_len, time_t now, jwt_claims_t *out);

#endif /* LIBTETRISAUTH_JWT_H */
