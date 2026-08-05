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
 * WHAT TRAVELS IS SIX FILES, NOT TWO: jwt.c, jwt.h, the b64url pair and the
 * json/json_handler pair. #53 argued for keeping both of those as statics in
 * here for exactly that reason and the repo owner reversed the call; each
 * header carries the note. Copy all six or none.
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

#include "libtetrisauth/b64url.h"
#include "libtetrisauth/json/json_handler.h"
#include "libtetrisauth/jwt.h"

/* HMAC-SHA256 output size. Local rather than libtetrissh's HMAC_LEN, because
 * this file links against nothing but -lcrypto and that is the point of it. */
#define JWT_SIG_LEN 32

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

/* A secret this file will use: non-NULL, at least JWT_SECRET_MIN_LEN bytes,
 * and small enough for OpenSSL's int length parameter. */
static int secret_ok(const unsigned char *secret, size_t secret_len) {
  return secret != NULL && secret_len >= JWT_SECRET_MIN_LEN &&
         secret_len <= (size_t)INT_MAX;
}

/*
 * Re-validate the name against the allowlist, build the payload with one
 * snprintf, base64url-encode header and payload, HMAC THE BYTES JUST BUILT,
 * append the encoded signature, copy the result out.
 *
 * Returns -1 rather than truncating if anything does not fit. Contract in
 * jwt.h.
 */
int jwt_mint(char *out, size_t out_len, const jwt_claims_t *claims,
             const unsigned char *secret, size_t secret_len) {
  if (out != NULL && out_len > 0)
    out[0] = '\0';
  if (out == NULL || claims == NULL || !secret_ok(secret, secret_len))
    return -1;

  /*
   * The emitter has no escaper, and it is safe without one only because #47
   * constrains usernames to [A-Za-z0-9_-]. That safety is a decision in
   * another ticket, so re-validate here rather than trust the caller:
   * widening the allowlist later would otherwise silently produce malformed
   * JSON in this function.
   */
  const char *name = claims->name;
  if (memchr(name, '\0', sizeof claims->name) == NULL)
    return -1;
  if (!auth_name_ok(name, strlen(name)))
    return -1;

  char pay[JWT_PAYLOAD_MAX];
  int pay_len =
      snprintf(pay, sizeof pay,
               "{\"sub\":%lld,\"name\":\"%s\",\"iat\":%lld,\"exp\":%lld}",
               claims->sub, name, claims->iat, claims->exp);
  if (pay_len < 0 || (size_t)pay_len >= sizeof pay)
    return -1;

  char tok[JWT_MAX_LEN];
  size_t n;
  int k;

  k = b64url_encode(tok, sizeof tok, (const unsigned char *)JWT_HDR_JSON,
                    sizeof JWT_HDR_JSON - 1);
  if (k < 0)
    return -1;
  n = (size_t)k;

  if (n + 1 >= sizeof tok)
    return -1;
  tok[n++] = '.';

  k = b64url_encode(tok + n, sizeof tok - n, (const unsigned char *)pay,
                    (size_t)pay_len);
  if (k < 0)
    return -1;
  n += (size_t)k;

  /* The MAC covers the bytes that ship, not a re-encoding of them: tok[0..n)
   * is already the token's first two segments and the dot between them. */
  unsigned char mac[JWT_SIG_LEN];
  if (hmac_sha256(mac, secret, secret_len, tok, n) != 0)
    return -1;

  if (n + 1 >= sizeof tok)
    return -1;
  tok[n++] = '.';

  k = b64url_encode(tok + n, sizeof tok - n, mac, sizeof mac);
  if (k < 0)
    return -1;
  n += (size_t)k;

  if (n + 1 > out_len)
    return -1;
  memcpy(out, tok, n + 1);
  return 0;
}

/*
 * In order: find exactly two dots and three non-empty segments; take the
 * signing input as a pointer and a length into the CALLER'S buffer; decode the
 * signature and reject it unless it is exactly 32 bytes; HMAC and
 * CRYPTO_memcmp.
 *
 * Only BELOW that compare does it declare the decoded header and payload
 * buffers and read anything, which is how "verify before you read claims" is
 * held by scope instead of by a comment. Then the header must carry only alg
 * and typ with alg being HS256, the payload must carry sub, name, iat and exp,
 * may carry anything else, and expires when now >= exp.
 */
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

  /* 1. Exactly two dots, three non-empty segments. */
  const char *dot1 = memchr(token, '.', len);
  if (dot1 == NULL || dot1 == token)
    return JWT_E_MALFORMED;
  const char *dot2 = memchr(dot1 + 1, '.', len - (size_t)(dot1 + 1 - token));
  if (dot2 == NULL || dot2 == dot1 + 1)
    return JWT_E_MALFORMED;
  size_t sig_seg_len = len - (size_t)(dot2 + 1 - token);
  if (sig_seg_len == 0 || memchr(dot2 + 1, '.', sig_seg_len) != NULL)
    return JWT_E_MALFORMED;

  /*
   * 2. The signing input is a pointer and a length INTO THE CALLER'S BUFFER.
   * Never copied, never re-encoded, never rebuilt - at this point in the
   * function nothing has been decoded, so there is nothing to rebuild it from.
   * That is the "sign over the received bytes" rule held by shape.
   */
  const char *signing = token;
  size_t signing_len = (size_t)(dot2 - token);

  /* 3. The signature, rejected on length before any comparison. */
  int want = b64url_decoded_len(sig_seg_len);
  if (want < 0)
    return JWT_E_MALFORMED;
  if (want != JWT_SIG_LEN)
    return JWT_E_SIGNATURE;
  unsigned char sig[JWT_SIG_LEN];
  if (b64url_decode(sig, sizeof sig, dot2 + 1, sig_seg_len) != JWT_SIG_LEN)
    return JWT_E_MALFORMED;

  /* 4. The MAC. */
  unsigned char mac[JWT_SIG_LEN];
  if (hmac_sha256(mac, secret, secret_len, signing, signing_len) != 0)
    return JWT_E_SIGNATURE;
  if (CRYPTO_memcmp(mac, sig, JWT_SIG_LEN) != 0)
    return JWT_E_SIGNATURE;

  /* ------------------------------------------------------------------- *
   * Everything below this line reads attacker-chosen bytes, and the      *
   * buffers it reads them into are DECLARED BELOW IT. Moving a claim     *
   * read above the compare means moving a declaration, which is a        *
   * visible edit rather than an accident. RFC 7519 s7.2 held by scope.   *
   * ------------------------------------------------------------------- */
  {
    char hdr[JWT_MAX_LEN], pay[JWT_MAX_LEN];
    json_member_t m;
    int hdr_len, pay_len, rc;

    hdr_len = b64url_decode((unsigned char *)hdr, sizeof hdr, token,
                            (size_t)(dot1 - token));
    if (hdr_len < 0)
      return JWT_E_MALFORMED;

    /*
     * 5. The header, which is strict: RFC 7519 s7.2 step 5 says reject header
     * parameters that are not understood. The payload below is the opposite,
     * and the asymmetry is RFC-mandated rather than an oversight.
     *
     * alg is compared here, after the MAC, and never dispatched on. See the
     * deviation note in jwt.h.
     */
    {
      json_iter_t it;
      json_member_t cur;
      int alg_seen = 0, typ_seen = 0;

      json_iter_init(&it, hdr, (size_t)hdr_len);
      while ((rc = json_next(&it, &cur)) == 1) {
        if (json_slice_is(cur.key, cur.key_len, "typ")) {
          if (typ_seen++)
            return JWT_E_ALG;
          continue; /* s5.1 makes typ advisory; we do not read its value */
        }
        if (!json_slice_is(cur.key, cur.key_len, "alg"))
          return JWT_E_ALG;
        if (alg_seen++)
          return JWT_E_ALG;
        if (cur.kind != JSON_STRING || !json_slice_is(cur.val, cur.val_len, "HS256"))
          return JWT_E_ALG;
      }
      if (rc < 0)
        return JWT_E_MALFORMED;
      if (!alg_seen)
        return JWT_E_ALG;
    }

    pay_len = b64url_decode((unsigned char *)pay, sizeof pay, dot1 + 1,
                            (size_t)(dot2 - (dot1 + 1)));
    if (pay_len < 0)
      return JWT_E_MALFORMED;

    /*
     * 6. The claims, which tolerate company: RFC 7519 s4 says claims that are
     * not understood MUST be ignored, so a fifth claim passes and nbf is
     * neither emitted nor checked.
     *
     * All four are required. #53's sketch left iat unread; requiring it makes
     * verify's output equal to mint's input, and a jwt_claims_t whose iat is
     * permanently zero after a successful verify is a trap for the next
     * reader. exp is required for the reason on the record: every JWT claim
     * is OPTIONAL, so a token with no exp otherwise reads as non-expiring.
     */
    rc = json_find(pay, (size_t)pay_len, "sub", &m);
    if (rc < 0)
      return JWT_E_MALFORMED;
    if (rc == 0 || m.kind != JSON_BARE || json_int(m.val, m.val_len, &out->sub))
      return JWT_E_CLAIMS;

    rc = json_find(pay, (size_t)pay_len, "iat", &m);
    if (rc < 0)
      return JWT_E_MALFORMED;
    if (rc == 0 || m.kind != JSON_BARE || json_int(m.val, m.val_len, &out->iat))
      return JWT_E_CLAIMS;

    rc = json_find(pay, (size_t)pay_len, "exp", &m);
    if (rc < 0)
      return JWT_E_MALFORMED;
    if (rc == 0 || m.kind != JSON_BARE || json_int(m.val, m.val_len, &out->exp))
      return JWT_E_CLAIMS;

    rc = json_find(pay, (size_t)pay_len, "name", &m);
    if (rc < 0)
      return JWT_E_MALFORMED;
    /* The slice is still escaped and nothing here unescapes it. '\' is not in
     * #47's allowlist, so an escaped name is a rejection rather than a
     * decode. */
    if (rc == 0 || m.kind != JSON_STRING || !auth_name_ok(m.val, m.val_len))
      return JWT_E_CLAIMS;
    memcpy(out->name, m.val, m.val_len);
    out->name[m.val_len] = '\0';

    /* 7. Expiry. Leeway is zero, and s4.1.4's wording is "on or after". */
    if ((long long)now >= out->exp) {
      memset(out, 0, sizeof *out);
      return JWT_E_EXPIRED;
    }
  }
  return JWT_OK;
}
