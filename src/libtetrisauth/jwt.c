/*
 * jwt.c - JWT/HS256 mint and verify. #53.
 *
 * Contract, and the reasoning that produced it, in
 * include/libtetrisauth/jwt.h. Read that first; this file holds the how.
 *
 * THIS FILE MUST NOT INCLUDE ANYTHING FROM libtetrissh, libhtttp, libcommon OR
 * libtetrisdb. Its only reason to exist as a separate pair is that it can be
 * copied into another tree and compile there against <openssl/hmac.h> and
 * <openssl/crypto.h> alone. bin/test_jwt links -lcrypto only, so breaking that
 * rule is a build failure rather than a review comment - which is the point.
 *
 * WHAT TRAVELS IS SIX FILES, NOT TWO: jwt.c, jwt.h, and the b64url and json
 * pairs in jwt_helper/. The directory name is the contract - everything in it
 * exists for this file, travels with it, and is not include/'s business.
 * Nothing else in libtetrisauth may reach into it. #53 argued for keeping both
 * as statics in here for exactly that reason and the repo owner reversed the
 * call; each header carries the note. Copy all six or none.
 *
 * What is left in here is the token: the fixed header string, the one snprintf
 * that is the whole JSON writer, the two HMAC call sites, and the two public
 * functions.
 *
 * Two mistakes in this file leave the tests green, which is why it is the one
 * file worth reading the header twice for:
 *   - reading a claim before the CRYPTO_memcmp;
 *   - signing over a re-encoding rather than the received bytes.
 * jwt_verify()'s shape is what makes both of those visible edits rather than
 * accidents: the signing input is a pointer into the caller's buffer, and the
 * decoded buffers are declared below the compare. Keep that shape.
 */

#include <limits.h>
#include <stdio.h>
#include <string.h>

#include <openssl/crypto.h>
#include <openssl/hmac.h>

#include "libtetrisauth/jwt.h"

/* Private to this file, and beside it rather than in include/ for exactly the
 * reason src/libtetrissh/common.h is: nothing outside jwt.c may call these. */
#include "jwt_helper/b64url.h"
#include "jwt_helper/json.h"

/* HMAC-SHA256 output size. Local rather than libtetrissh's HMAC_LEN, because
 * this file links against nothing but -lcrypto and that is the point of it. */
#define JWT_SIG_LEN 32

/* #47's username cap, which is why jwt_claims_t.name is char[16]. */
#define JWT_NAME_MAX 15

/* Longest payload the emitter below can produce: {"sub": 7 + 20 for a full
 * long long, ,"name":" 9 + 15 + " 1, ,"iat": 7 + 20, ,"exp": 7 + 20, } 1 =
 * 107. Rounded up, and snprintf is checked rather than trusted. */
#define JWT_PAYLOAD_MAX 128

/*
 * The header as the bytes it encodes, not as its precomputed base64url
 * constant eyJhbGciOiJIUzI1NiIsInR5cCI6IkpXVCJ9. The constant saves one call
 * on a fixed string and costs the source containing the thing it is encoding;
 * it would also make two encode paths where there is now one.
 */
static const char JWT_HDR_JSON[] = "{\"alg\":\"HS256\",\"typ\":\"JWT\"}";

/* One HMAC(EVP_sha256(), ...) call into mac[JWT_SIG_LEN]. Returns 0 on
 * success. This and the single CRYPTO_memcmp in jwt_verify() are the entire
 * duplication from libtetrissh, and the entire price of this file being
 * copyable into another tree. */
static int hmac_sha256(unsigned char mac[JWT_SIG_LEN],
                       const unsigned char *secret, size_t secret_len,
                       const void *msg, size_t msg_len) {
  unsigned int mac_len = 0;
  if (HMAC(EVP_sha256(), secret, (int)secret_len, (const unsigned char *)msg,
           msg_len, mac, &mac_len) == NULL)
    return -1;
  return mac_len == JWT_SIG_LEN ? 0 : -1;
}

/*
 * Is this #47's allowlist: [A-Za-z0-9_-], 1 to JWT_NAME_MAX characters.
 *
 * Not a JSON rule and not a token rule, and it lives here rather than beside
 * the reader because it is what makes the escaper-free emitter safe: no
 * character in that set needs escaping, so write_payload() can format a name
 * straight into a JSON string. Widen the allowlist and that emitter starts
 * producing malformed JSON, which is why jwt_mint() re-checks rather than
 * trusting its caller.
 *
 * Case is not folded here; folding is the account layer's job. #55 will want
 * this same rule for its 400, and at that point it belongs in tetrisauth.h's
 * pair with the fold - copying it there and deleting it here is the move, not
 * reaching into the token layer for it.
 */
static int name_ok(const char *s, size_t len) {
  if (len == 0 || len > JWT_NAME_MAX)
    return 0;
  for (size_t i = 0; i < len; i++) {
    char c = s[i];
    if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
        (c >= '0' && c <= '9') || c == '_' || c == '-')
      continue;
    return 0;
  }
  return 1;
}

/* A secret this file will use: non-NULL, at least JWT_SECRET_MIN_LEN bytes,
 * and small enough for OpenSSL's int length parameter. */
static int secret_ok(const unsigned char *secret, size_t secret_len) {
  return secret != NULL && secret_len >= JWT_SECRET_MIN_LEN &&
         secret_len <= (size_t)INT_MAX;
}

/* ====================================================================== *
 * Minting                                                                 *
 * ====================================================================== */

/*
 * The whole JSON writer: one snprintf over a fixed format. Returns the
 * payload's length, or -1.
 *
 * There is no escaper, and none is needed only because #47 constrains
 * usernames to [A-Za-z0-9_-]. That safety is a decision in another ticket, so
 * the name is re-validated here rather than trusted: widening the allowlist
 * later would otherwise silently produce malformed JSON in this function.
 */
static int write_payload(char *pay, size_t cap, const jwt_claims_t *claims) {
  if (memchr(claims->name, '\0', sizeof claims->name) == NULL)
    return -1;
  if (!name_ok(claims->name, strlen(claims->name)))
    return -1;

  int n = snprintf(pay, cap,
                   "{\"sub\":%lld,\"name\":\"%s\",\"iat\":%lld,\"exp\":%lld}",
                   claims->sub, claims->name, claims->iat, claims->exp);
  return (n < 0 || (size_t)n >= cap) ? -1 : n;
}

/*
 * header '.' payload '.' signature, NUL-terminated. Returns the token's
 * length, or -1 if any of it does not fit.
 *
 * THE MAC COVERS THE BYTES THAT SHIP. When hmac_sha256() is called, tok[0..n)
 * is already the first two segments and the dot between them, so what is
 * signed is exactly what the verifier will receive - not a re-encoding of the
 * values it was built from.
 */
static int write_token(char *tok, size_t cap, const char *pay, size_t pay_len,
                       const unsigned char *secret, size_t secret_len) {
  int k = b64url_encode(tok, cap, (const unsigned char *)JWT_HDR_JSON,
                        sizeof JWT_HDR_JSON - 1);
  if (k < 0)
    return -1;
  size_t n = (size_t)k;

  if (n + 1 >= cap)
    return -1;
  tok[n++] = '.';

  k = b64url_encode(tok + n, cap - n, (const unsigned char *)pay, pay_len);
  if (k < 0)
    return -1;
  n += (size_t)k;

  unsigned char mac[JWT_SIG_LEN];
  if (hmac_sha256(mac, secret, secret_len, tok, n) != 0)
    return -1;

  if (n + 1 >= cap)
    return -1;
  tok[n++] = '.';

  k = b64url_encode(tok + n, cap - n, mac, sizeof mac);
  if (k < 0)
    return -1;
  return (int)(n + (size_t)k);
}

/* Build the payload, build the token, hand it over. Returns -1 rather than
 * truncating if anything does not fit. Contract in jwt.h. */
int jwt_mint(char *out, size_t out_len, const jwt_claims_t *claims,
             const unsigned char *secret, size_t secret_len) {
  if (out != NULL && out_len > 0)
    out[0] = '\0';
  if (out == NULL || claims == NULL || !secret_ok(secret, secret_len))
    return -1;

  char pay[JWT_PAYLOAD_MAX];
  int pay_len = write_payload(pay, sizeof pay, claims);
  if (pay_len < 0)
    return -1;

  char tok[JWT_MAX_LEN];
  int tok_len =
      write_token(tok, sizeof tok, pay, (size_t)pay_len, secret, secret_len);
  if (tok_len < 0)
    return -1;

  if ((size_t)tok_len + 1 > out_len)
    return -1;
  memcpy(out, tok, (size_t)tok_len + 1);
  return 0;
}

/* ====================================================================== *
 * Verifying                                                               *
 *                                                                         *
 * Four steps, one function each, called in RFC 7519 s7.2's order by        *
 * jwt_verify() at the bottom. The split is what holds the file's two       *
 * silent-failure rules:                                                    *
 *                                                                          *
 *  - NOTHING DECODES A SEGMENT UNTIL check_signature() HAS RETURNED         *
 *    JWT_OK. The buffers a claim would be read from live inside             *
 *    check_header() and read_claims() and do not exist in jwt_verify()'s    *
 *    frame at all, so reading a claim early means moving a CALL, which is   *
 *    a visible edit rather than an accident.                                *
 *  - THE SIGNING INPUT IS NEVER REBUILT. split_token() hands back a pointer  *
 *    and a length into the caller's buffer and nothing else ever produces    *
 *    one, so there is no re-encoding available to sign by mistake.           *
 * ====================================================================== */

/* A slice of the token. Pointer and length into the CALLER'S buffer; nothing
 * here is ever copied. */
typedef struct {
  const char *p;
  size_t len;
} seg_t;

typedef struct {
  seg_t hdr, pay, sig;
  seg_t signing; /* hdr through the end of pay: the bytes the MAC covers */
} jwt_parts_t;

/* Exactly two dots and three non-empty segments. */
static jwt_result_t split_token(const char *token, size_t len,
                                jwt_parts_t *out) {
  const char *dot1 = memchr(token, '.', len);
  if (dot1 == NULL || dot1 == token)
    return JWT_E_MALFORMED;

  const char *dot2 = memchr(dot1 + 1, '.', len - (size_t)(dot1 + 1 - token));
  if (dot2 == NULL || dot2 == dot1 + 1)
    return JWT_E_MALFORMED;

  const char *sig = dot2 + 1;
  size_t sig_len = len - (size_t)(sig - token);
  if (sig_len == 0 || memchr(sig, '.', sig_len) != NULL)
    return JWT_E_MALFORMED;

  out->hdr.p = token;
  out->hdr.len = (size_t)(dot1 - token);
  out->pay.p = dot1 + 1;
  out->pay.len = (size_t)(dot2 - (dot1 + 1));
  out->sig.p = sig;
  out->sig.len = sig_len;

  /* The received bytes, verbatim. This is the only place a signing input is
   * ever constructed, and it is constructed before anything has been decoded -
   * so the re-encoding that would differ in whitespace or key order does not
   * exist to be signed. */
  out->signing.p = token;
  out->signing.len = (size_t)(dot2 - token);
  return JWT_OK;
}

/* Decode the signature, reject it on length BEFORE any comparison, then MAC
 * the signing input and compare in constant time. */
static jwt_result_t check_signature(seg_t signing, seg_t sig_seg,
                                    const unsigned char *secret,
                                    size_t secret_len) {
  int want = b64url_decoded_len(sig_seg.len);
  if (want < 0)
    return JWT_E_MALFORMED;
  if (want != JWT_SIG_LEN)
    return JWT_E_SIGNATURE;

  unsigned char sig[JWT_SIG_LEN];
  if (b64url_decode(sig, sizeof sig, sig_seg.p, sig_seg.len) != JWT_SIG_LEN)
    return JWT_E_MALFORMED;

  unsigned char mac[JWT_SIG_LEN];
  if (hmac_sha256(mac, secret, secret_len, signing.p, signing.len) != 0)
    return JWT_E_SIGNATURE;
  return CRYPTO_memcmp(mac, sig, JWT_SIG_LEN) == 0 ? JWT_OK : JWT_E_SIGNATURE;
}

/*
 * The header, which is strict: RFC 7519 s7.2 step 5 says reject header
 * parameters that are not understood. The payload below is the opposite, and
 * the asymmetry is RFC-mandated rather than an oversight.
 *
 * alg is read here, after the MAC, and is compared rather than dispatched on.
 * See the deviation note in jwt.h. typ is accepted and its value ignored, per
 * s5.1, which makes it advisory.
 */
static jwt_result_t check_header(seg_t hdr) {
  char json[JWT_MAX_LEN];
  int len = b64url_decode((unsigned char *)json, sizeof json, hdr.p, hdr.len);
  if (len < 0)
    return JWT_E_MALFORMED;

  json_iter_t it;
  json_member_t m;
  int alg_seen = 0, typ_seen = 0, rc;

  json_iter_init(&it, json, (size_t)len);
  while ((rc = json_next(&it, &m)) == 1) {
    if (json_slice_is(m.key, m.key_len, "typ")) {
      if (typ_seen++)
        return JWT_E_ALG;
      continue;
    }
    if (!json_slice_is(m.key, m.key_len, "alg"))
      return JWT_E_ALG;
    if (alg_seen++)
      return JWT_E_ALG;
    if (m.kind != JSON_STRING || !json_slice_is(m.val, m.val_len, "HS256"))
      return JWT_E_ALG;
  }
  if (rc < 0)
    return JWT_E_MALFORMED;
  return alg_seen ? JWT_OK : JWT_E_ALG;
}

/* One required integer claim. Absent, duplicated, quoted, fractional or
 * out of range are all rejections. */
static jwt_result_t claim_int(const char *json, size_t len, const char *key,
                              long long *out) {
  json_member_t m;
  int rc = json_find(json, len, key, &m);
  if (rc < 0)
    return JWT_E_MALFORMED;
  if (rc == 0 || m.kind != JSON_BARE || json_int(m.val, m.val_len, out) != 0)
    return JWT_E_CLAIMS;
  return JWT_OK;
}

/*
 * The claims, which tolerate company: RFC 7519 s4 says claims that are not
 * understood MUST be ignored, so a fifth claim passes and nbf is neither
 * emitted nor checked.
 *
 * All four are required. #53's sketch left iat unread; requiring it makes
 * verify's output equal to mint's input, and a jwt_claims_t whose iat is
 * permanently zero after a successful verify is a trap for the next reader.
 * exp is required for the reason on the record: every JWT claim is OPTIONAL,
 * so a token with no exp otherwise reads as non-expiring.
 */
static jwt_result_t read_claims(seg_t pay, jwt_claims_t *out) {
  char json[JWT_MAX_LEN];
  int len = b64url_decode((unsigned char *)json, sizeof json, pay.p, pay.len);
  if (len < 0)
    return JWT_E_MALFORMED;

  jwt_result_t rc;
  if ((rc = claim_int(json, (size_t)len, "sub", &out->sub)) != JWT_OK)
    return rc;
  if ((rc = claim_int(json, (size_t)len, "iat", &out->iat)) != JWT_OK)
    return rc;
  if ((rc = claim_int(json, (size_t)len, "exp", &out->exp)) != JWT_OK)
    return rc;

  json_member_t m;
  int found = json_find(json, (size_t)len, "name", &m);
  if (found < 0)
    return JWT_E_MALFORMED;
  /* The slice is still escaped and nothing here unescapes it. '\' is not in
   * #47's allowlist, so an escaped name is a rejection rather than a decode. */
  if (found == 0 || m.kind != JSON_STRING || !name_ok(m.val, m.val_len))
    return JWT_E_CLAIMS;
  memcpy(out->name, m.val, m.val_len);
  out->name[m.val_len] = '\0';
  return JWT_OK;
}

/* The step order, and nothing else. Contract in jwt.h. */
jwt_result_t jwt_verify(const char *token, const unsigned char *secret,
                        size_t secret_len, time_t now, jwt_claims_t *out) {
  if (out != NULL)
    memset(out, 0, sizeof *out);
  if (token == NULL || out == NULL)
    return JWT_E_MALFORMED;
  /* A caller error rather than a property of the token, reported as the most
   * conservative rejection this enum has. */
  if (!secret_ok(secret, secret_len))
    return JWT_E_MALFORMED;

  size_t len = strnlen(token, JWT_MAX_LEN);
  if (len == JWT_MAX_LEN)
    return JWT_E_MALFORMED; /* longer than anything this file mints */

  jwt_parts_t parts;
  jwt_result_t rc = split_token(token, len, &parts);
  if (rc != JWT_OK)
    return rc;

  rc = check_signature(parts.signing, parts.sig, secret, secret_len);
  if (rc != JWT_OK)
    return rc;

  /* Past this point the bytes are trusted, and only past this point is any of
   * them decoded. */
  rc = check_header(parts.hdr);
  if (rc != JWT_OK)
    return rc;

  rc = read_claims(parts.pay, out);
  if (rc != JWT_OK) {
    memset(out, 0, sizeof *out);
    return rc;
  }

  /* Leeway is zero, and s4.1.4's wording is "on or after". */
  if ((long long)now >= out->exp) {
    memset(out, 0, sizeof *out);
    return JWT_E_EXPIRED;
  }
  return JWT_OK;
}
