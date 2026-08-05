#ifndef LIBTETRISAUTH_JWT_H
#define LIBTETRISAUTH_JWT_H

/*
 * jwt.h - a JWT/HS256 minter and verifier that depends on nothing but OpenSSL.
 *
 * THIS FILE PAIR EXISTS TO TRAVEL. Nothing in tetriSH ever verifies a token:
 * the mint goes into the LOGIN/REGISTER 200 body and the client discards it
 * (#46 decision 5). It is a real JWT rather than a fixed-layout signed blob,
 * and it implements verify as well as mint, for one reason on the record -
 * this auth layer is intended for reuse in a more security-serious system, and
 * that system wants a standard artifact and the risky half of the layer rather
 * than the easy half.
 *
 * So the single requirement that actually constrains this file is that it can
 * be copied into another tree and compile there. That is why it lives outside
 * src/libtetrissh/ even though that library already has the HMAC() and
 * CRYPTO_memcmp patterns: common.h drags in <openssl/rsa.h>, <openssl/x509.h>,
 * the whole certificate surface and a SecureFTP project comment, and buying a
 * transport library to reach 15 lines is the wrong trade. The 15 lines are
 * copied, not linked - the same trade src/tetrisd/session.c:36-41 already
 * makes, for the same reason.
 *
 * make test enforces that boundary rather than trusting it: bin/test_jwt is
 * compiled against jwt.c, jwt_helper/b64url.c and jwt_helper/json.c and linked
 * with
 * -lcrypto only, so reaching for a libtetrissh, libhtttp or libcommon symbol
 * from any of them stops it linking immediately.
 *
 * WHAT TRAVELS IS SIX FILES: this header, jwt.c, and the b64url and json pairs
 * in src/libtetrisauth/jwt_helper/. Those two headers are private and stay out
 * of include/ - the directory name is the contract, and nothing else in
 * libtetrisauth may reach into it. #53 wanted both kept as statics inside
 * jwt.c so that the answer was two; that call was reversed.
 *
 * The exact strength of that guard, since #53 states it slightly too strongly
 * and an implementer should not over-trust it: it catches USING a symbol, not
 * merely including a header. A bare #include "libtetrissh/tetrissh.h" compiles
 * and links fine, because that header is declarations plus OpenSSL headers.
 * Verified rather than assumed. It still catches the case that matters - the
 * reason to reach across is to call load_private_key() or the HMAC helpers -
 * but a bare include has to be caught by review.
 *
 *
 * NO ALLOCATION ANYWHERE, and the shape holds two rules structurally
 *
 * Fixed buffers throughout, sized off JWT_MAX_LEN. No cleanup path, no error
 * branch that has to free, nothing to leak in a forked session process.
 *
 * jwt_verify() computes the MAC over token[0 .. second_dot) as a pointer and
 * a length INTO THE CALLER'S BUFFER - never copied, never re-encoded, never
 * rebuilt - and the only code that decodes a segment lives in check_header()
 * and read_claims(), which jwt_verify() calls after check_signature() has
 * returned JWT_OK. So RFC 7519 section 7.2's "verify before you read claims"
 * is held by call order rather than by a comment: the buffers a claim would be
 * read from do not exist in jwt_verify()'s frame at all, so reading one early
 * means moving a CALL, which is a visible edit rather than an accident. The
 * companion rule, "sign over the original received bytes and never a
 * re-encoding", is held by the same split - split_token() is the only thing
 * that ever produces a signing input, and it produces it before anything has
 * been decoded, so there is no re-encoding available to sign by mistake.
 *
 * ONE DELIBERATE DEVIATION FROM RFC 7519 section 7.2's STEP ORDER: alg is
 * checked AFTER the MAC. The RFC's order exists so a multi-algorithm library
 * can read alg to learn which key and algorithm to validate with. We hard-code
 * HS256 and never dispatch on alg, so deferring the header parse strictly
 * reduces the attacker-controlled parsing that happens before the signature is
 * trusted. RFC 8725 section 3.1's actual requirement - the caller specifies the
 * permitted algorithms - is satisfied either way. An `alg: none` token carrying
 * a valid HMAC still fails: at the alg compare if the HMAC really is valid
 * under our secret, at the MAC check otherwise.
 *
 * HEADER AND PAYLOAD STRICTNESS ARE ASYMMETRIC ON PURPOSE, and the asymmetry
 * is RFC-mandated rather than an oversight. The header scanner rejects any key
 * other than alg and typ (7519 section 7.2 step 5: reject header parameters
 * not understood). The payload scanner tolerates unknown claims (7519
 * section 4: claims not understood MUST be ignored). nbf is neither emitted
 * nor checked; if one appears it is an ignored claim under that rule.
 *
 * LEEWAY IS ZERO. RFC 7519 section 4.1.4 gives a ceiling of "no more than a
 * few minutes" and no number. Issuer and verifier are the same machine here,
 * and the only verifier in this repo is the test suite, where a nonzero leeway
 * makes the "just before exp passes, at or past it fails" boundary fuzzy. A
 * constant 0 naming the RFC's ceiling is more honest than an invented 60, and
 * the reuse project, which has a real clock-skew story, promotes it to a
 * parameter with a one-line change. Comparison is `now >= exp` rejects, per
 * section 4.1.4's "on or after".
 *
 * exp is REQUIRED, not merely checked when present. All JWT claims are
 * OPTIONAL, so a token with no exp otherwise reads as non-expiring.
 *
 * So are the other three. #53's sketch named four call sites and left iat
 * unread, but a jwt_claims_t whose iat is permanently zero after a successful
 * verify is a trap for the next reader, and requiring all four makes verify's
 * output equal to mint's input. This file accepts only tokens shaped like the
 * ones it mints, which is the same rule that rejects a non-integer exp.
 *
 * NO JSON WRITER AND NO JSON PARSER. Emit is one snprintf over a fixed format
 * with no escaper; read is a flat single-pass key scanner returning slices,
 * which rejects nesting, rejects duplicate keys, and never unescapes anything.
 * The emitter needs no escaper only because #47 constrains usernames to
 * [A-Za-z0-9_-], and that safety is a decision in another ticket - so
 * jwt_mint() RE-VALIDATES name against the allowlist and fails rather than
 * trusting its caller. Widening the allowlist later would otherwise silently
 * produce malformed JSON here.
 *
 * base64url is hand-rolled and table-driven with no OpenSSL involvement:
 * EVP_DecodeBlock makes the caller re-pad, subtract its own padding from the
 * return value, and validate the alphabet anyway, and after writing that walk
 * you are three lines from having decoded it. The table version has no length
 * arithmetic to get wrong.
 *
 * Rationale in full: issues #45 (research), #46 (scheme), #53 (encoding).
 */

#include <stddef.h>
#include <time.h>

#define JWT_MAX_LEN        256 /* longest token this can mint or accept, + NUL.
                                * Real maximum is 185: header 36, payload 104
                                * at a 15-char name and a 10-digit id,
                                * signature 43, two dots.                     */
#define JWT_SECRET_MIN_LEN 32  /* RFC 7518 3.2: at least the hash output size */

typedef struct {
    long long sub;      /* user id                              */
    char      name[16]; /* 15 + NUL, #47's cap                  */
    long long iat;
    long long exp;
} jwt_claims_t;

/*
 * Write a NUL-terminated token to out. Returns 0, or -1 on a bad claim (a name
 * outside #47's allowlist), a secret shorter than JWT_SECRET_MIN_LEN, or an
 * out buffer too small.
 *
 * iat and exp are INPUTS, not computed here: the caller derives them from its
 * own now and auth_token_ttl. The secret is (pointer, length) and the clock is
 * an explicit time_t, so this file reads no file and never calls time(NULL).
 * That is what makes expiry testable without clock mocking and a hardcoded
 * known-answer vector possible at all.
 */
int jwt_mint(char *out, size_t out_len, const jwt_claims_t *claims,
             const unsigned char *secret, size_t secret_len);

/*
 * Why a token was rejected.
 *
 * The distinct codes exist for the test suite, which is the only consumer that
 * will ever exist in this repo: they let a test assert that a flipped byte in
 * segment 3 comes back JWT_E_SIGNATURE rather than passing because it happened
 * to be reported as malformed.
 *
 * THESE MUST NEVER REACH A NETWORK PEER. In this repo they cannot, because
 * nothing here verifies a token. The reuse project inherits that warning here,
 * where it can be tripped over.
 */
typedef enum {
    JWT_OK = 0,
    JWT_E_MALFORMED, /* not three segments, bad base64url, bad JSON shape   */
    JWT_E_SIGNATURE, /* MAC mismatch, or a signature that is not 32 bytes   */
    JWT_E_ALG,       /* alg absent, not "HS256", or an unknown header param */
    JWT_E_CLAIMS,    /* a required claim missing or malformed               */
    JWT_E_EXPIRED
} jwt_result_t;

/* Verify and, on JWT_OK, fill *out. now is compared against exp with zero
 * leeway; see the header comment for the step order and what is required. */
jwt_result_t jwt_verify(const char *token,
                        const unsigned char *secret, size_t secret_len,
                        time_t now, jwt_claims_t *out);

#endif /* LIBTETRISAUTH_JWT_H */
