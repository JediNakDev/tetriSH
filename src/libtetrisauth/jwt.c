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
 * base64url and the JSON scanner are statics in here, not a second file pair.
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

/* HMAC-SHA256 output size. Local rather than libtetrissh's HMAC_LEN, because
 * this file links against nothing but -lcrypto and that is the point of it. */
#define JWT_SIG_LEN 32

/* #47's cap; jwt_claims_t.name is that plus the NUL. */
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

/* ====================================================================== *
 * base64url, RFC 4648 s5, unpadded                                       *
 *                                                                        *
 * Hand-rolled and table-driven in both directions, with no OpenSSL        *
 * involvement at all.                                                     *
 *                                                                         *
 * EVP_DecodeUpdate and BIO_f_base64 are not options: both treat '-' as a   *
 * soft end-of-input character and '-' is a base64url data character.       *
 * EVP_DecodeBlock would work, but it makes its caller re-pad the segment   *
 * to a multiple of 4, subtract its own padding count from a return value   *
 * that is always a multiple of 3, and then walk the segment anyway to      *
 * reject the whitespace, '+' and '/' it tolerates. Once that walk is       *
 * written the decode is three lines away, so calling OpenSSL after it is   *
 * added work rather than saved work - and the padding arithmetic is        *
 * exactly the kind of invariant a reader has to hold in their head to keep *
 * the function correct. Here output length is a pure function of input     *
 * length. Encode follows decode in the same idiom so that whoever fixes    *
 * one reads both. #53 s2.                                                  *
 * ====================================================================== */

static const char B64_ENC[64] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";

/*
 * 6-bit value of each byte, -1 for everything outside the alphabet. RFC 4648
 * s3.3 strictness costs nothing here: '+', '/', '=', CR, LF and space are
 * rejected because they are not in the table, not because someone remembered
 * to check for them.
 */
static const signed char B64_DEC[256] = {
    /* 0x00 */ -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    /* 0x10 */ -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    /* 0x20 */ -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, 62, -1, -1,
    /* 0x30 */ 52, 53, 54, 55, 56, 57, 58, 59, 60, 61, -1, -1, -1, -1, -1, -1,
    /* 0x40 */ -1, 0,  1,  2,  3,  4,  5,  6,  7,  8,  9,  10, 11, 12, 13, 14,
    /* 0x50 */ 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, -1, -1, -1, -1, 63,
    /* 0x60 */ -1, 26, 27, 28, 29, 30, 31, 32, 33, 34, 35, 36, 37, 38, 39, 40,
    /* 0x70 */ 41, 42, 43, 44, 45, 46, 47, 48, 49, 50, 51, -1, -1, -1, -1, -1,
    /* 0x80 */ -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    /* 0x90 */ -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    /* 0xa0 */ -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    /* 0xb0 */ -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    /* 0xc0 */ -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    /* 0xd0 */ -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    /* 0xe0 */ -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    /* 0xf0 */ -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
};

/*
 * Bytes b64url_decode() writes for a segment of in_len characters, or -1 if
 * in_len is impossible: an unpadded base64 tail is 4n, 4n+2 or 4n+3 characters
 * and never 4n+1.
 */
static int b64url_decoded_len(size_t in_len) {
  size_t rem = in_len % 4;
  if (rem == 1)
    return -1;
  return (int)(in_len / 4 * 3 + (rem == 0 ? 0 : rem - 1));
}

/*
 * Decode in_len characters into out. Returns the number of bytes written, or
 * -1 on a character outside the alphabet, an impossible length, non-canonical
 * trailing bits, or an out buffer too small.
 */
static int b64url_decode(unsigned char *out, size_t out_cap, const char *in,
                         size_t in_len) {
  int want = b64url_decoded_len(in_len);
  if (want < 0 || (size_t)want > out_cap)
    return -1;

  size_t o = 0, i = 0;
  for (; i + 4 <= in_len; i += 4) {
    int a = B64_DEC[(unsigned char)in[i]];
    int b = B64_DEC[(unsigned char)in[i + 1]];
    int c = B64_DEC[(unsigned char)in[i + 2]];
    int d = B64_DEC[(unsigned char)in[i + 3]];
    if (a < 0 || b < 0 || c < 0 || d < 0)
      return -1;
    unsigned v =
        (unsigned)a << 18 | (unsigned)b << 12 | (unsigned)c << 6 | (unsigned)d;
    out[o++] = (unsigned char)(v >> 16);
    out[o++] = (unsigned char)(v >> 8);
    out[o++] = (unsigned char)v;
  }

  size_t rem = in_len - i;
  if (rem >= 2) {
    int a = B64_DEC[(unsigned char)in[i]];
    int b = B64_DEC[(unsigned char)in[i + 1]];
    if (a < 0 || b < 0)
      return -1;
    unsigned v = (unsigned)a << 18 | (unsigned)b << 12;
    if (rem == 3) {
      int c = B64_DEC[(unsigned char)in[i + 2]];
      if (c < 0)
        return -1;
      v |= (unsigned)c << 6;
    }
    /*
     * The bits a short tail does not spend must be zero. Two characters carry
     * 12 bits and yield one byte, three carry 18 and yield two. Requiring the
     * remainder to be zero keeps the encoding canonical, so a token cannot be
     * rewritten into a different string that still verifies. Every encoder,
     * including the one below, zero-fills them.
     */
    if ((v & (rem == 2 ? 0xffffu : 0xffu)) != 0)
      return -1;
    out[o++] = (unsigned char)(v >> 16);
    if (rem == 3)
      out[o++] = (unsigned char)(v >> 8);
  }
  return (int)o;
}

/*
 * Encode in_len bytes as unpadded base64url and NUL-terminate. Returns the
 * number of characters written, or -1 if out_cap cannot hold them plus the
 * terminator.
 */
static int b64url_encode(char *out, size_t out_cap, const unsigned char *in,
                         size_t in_len) {
  size_t rem = in_len % 3;
  size_t need = in_len / 3 * 4 + (rem == 0 ? 0 : rem + 1);
  if (need + 1 > out_cap)
    return -1;

  size_t o = 0, i = 0;
  for (; i + 3 <= in_len; i += 3) {
    unsigned v =
        (unsigned)in[i] << 16 | (unsigned)in[i + 1] << 8 | (unsigned)in[i + 2];
    out[o++] = B64_ENC[v >> 18 & 63];
    out[o++] = B64_ENC[v >> 12 & 63];
    out[o++] = B64_ENC[v >> 6 & 63];
    out[o++] = B64_ENC[v & 63];
  }
  if (rem > 0) {
    unsigned v = (unsigned)in[i] << 16;
    if (rem == 2)
      v |= (unsigned)in[i + 1] << 8;
    out[o++] = B64_ENC[v >> 18 & 63];
    out[o++] = B64_ENC[v >> 12 & 63];
    if (rem == 2)
      out[o++] = B64_ENC[v >> 6 & 63];
  }
  out[o] = '\0';
  return (int)o;
}

/* ====================================================================== *
 * The JSON layer: no writer, no parser                                    *
 *                                                                         *
 * Emit is one snprintf over a fixed format with no escaper (see            *
 * jwt_mint). Read is this: a single-pass walk that hands back each         *
 * top-level member as a pair of slices into the caller's buffer and never  *
 * builds a value model.                                                    *
 *                                                                          *
 * Four properties, each chosen rather than fallen into:                     *
 *                                                                           *
 *  - NESTING IS REJECTED OUTRIGHT. A '{' or '[' where a value belongs fails. *
 *    The shapes we accept are flat and known, and refusing nesting removes   *
 *    the recursion, the depth limit that would otherwise be needed, and      *
 *    attacker-controlled stack growth as a category. One branch, and it is   *
 *    the largest safety win in the design.                                   *
 *  - STRING SLICES COME BACK STILL ESCAPED and are never unescaped. There is  *
 *    no unescaper in this file. name is checked against #47's allowlist and   *
 *    '\' is not in it, so an escaped name is a rejection rather than a        *
 *    decode. The entire escape-decoding surface, which is where hand-rolled   *
 *    JSON readers historically go wrong, does not exist. The walk understands *
 *    '\' only well enough not to mistake \" for the end of a string.          *
 *  - DUPLICATE KEYS REJECT THE TOKEN. RFC 7519 leaves duplicate member        *
 *    behaviour to the parser, and "last one wins" is how a smuggled claim     *
 *    gets past a check that read the first one. Detection covers the keys     *
 *    that are actually read, which is every key that can change an outcome.   *
 *    The walk is already one pass, so counting hits is free.                  *
 *  - INTEGERS GO THROUGH json_int, NOT strtol. The slice is not               *
 *    NUL-terminated, and strtol would accept leading whitespace and a leading *
 *    '+' and stop silently at the first junk character.                       *
 *                                                                             *
 * One deliberate narrowing: RFC 7519 s2 permits non-integer NumericDate        *
 * values, so a conformant "exp":1.5 from some other issuer is rejected here.   *
 * This file accepts only tokens shaped like the ones it mints. #53 s3.         *
 * ====================================================================== */

typedef enum {
  JSON_STRING, /* slice excludes the quotes and is still escaped   */
  JSON_BARE    /* a bare token; only json_int() validates its text */
} json_kind_t;

typedef struct {
  const char *key;
  size_t key_len;
  const char *val;
  size_t val_len;
  json_kind_t kind;
} json_member_t;

typedef struct {
  const char *p; /* just past the last value yielded */
  const char *end;
  size_t count; /* members yielded so far */
} json_iter_t;

static void json_iter_init(json_iter_t *it, const char *buf, size_t len) {
  it->p = buf;
  it->end = buf + len;
  it->count = 0;
}

static const char *skip_ws(const char *p, const char *end) {
  while (p < end && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r'))
    p++;
  return p;
}

/* Nothing but whitespace may follow the closing brace. */
static int json_end(const char *p, const char *end) {
  return skip_ws(p, end) == end ? 0 : -1;
}

/*
 * Scan a quoted string starting at *p, which must be the opening quote. On
 * success *p lands just past the closing quote and the slice excludes both.
 */
static int json_string(const char **p, const char *end, const char **val,
                       size_t *val_len) {
  const char *q = *p + 1;
  const char *start = q;

  while (q < end && *q != '"') {
    if ((unsigned char)*q < 0x20)
      return -1; /* raw control character; RFC 8259 s7 */
    if (*q == '\\') {
      q++; /* just enough understanding of '\' not to stop at \" */
      if (q == end)
        return -1;
    }
    q++;
  }
  if (q == end)
    return -1;

  *val = start;
  *val_len = (size_t)(q - start);
  *p = q + 1;
  return 0;
}

/*
 * Yield the next top-level member. Returns 1 with *m filled, 0 at the closing
 * brace with nothing after it, or -1 on anything malformed - which includes a
 * nested value, a missing or trailing comma, and trailing bytes.
 */
static int json_next(json_iter_t *it, json_member_t *m) {
  const char *end = it->end;
  const char *p;

  if (it->count == 0) {
    p = skip_ws(it->p, end);
    if (p == end || *p++ != '{')
      return -1;
    p = skip_ws(p, end);
    if (p < end && *p == '}')
      return json_end(p + 1, end); /* {} */
  } else {
    p = skip_ws(it->p, end);
    if (p == end)
      return -1; /* no closing brace */
    if (*p == '}')
      return json_end(p + 1, end);
    if (*p++ != ',')
      return -1; /* two members with nothing between them */
    p = skip_ws(p, end);
    /* A '}' here is a trailing comma, and falls into the key check below. */
  }

  if (p == end || *p != '"')
    return -1;
  if (json_string(&p, end, &m->key, &m->key_len) != 0)
    return -1;

  p = skip_ws(p, end);
  if (p == end || *p++ != ':')
    return -1;
  p = skip_ws(p, end);
  if (p == end)
    return -1;

  if (*p == '"') {
    m->kind = JSON_STRING;
    if (json_string(&p, end, &m->val, &m->val_len) != 0)
      return -1;
  } else if (*p == '{' || *p == '[') {
    return -1; /* nesting; see the block comment above */
  } else {
    const char *start = p;
    while (p < end && *p != ',' && *p != '}' && *p != ' ' && *p != '\t' &&
           *p != '\n' && *p != '\r')
      p++;
    if (p == start)
      return -1;
    m->kind = JSON_BARE;
    m->val = start;
    m->val_len = (size_t)(p - start);
  }

  it->p = p;
  it->count++;
  return 1;
}

/* A slice equals a NUL-terminated literal. Neither side is unescaped, so an
 * escaped spelling of a key simply is not that key. */
static int slice_is(const char *s, size_t len, const char *lit) {
  return strlen(lit) == len && memcmp(s, lit, len) == 0;
}

/*
 * Find key at the top level. Returns 1 with *m filled, 0 if absent, or -1 if
 * the object is malformed or the key appears more than once.
 */
static int json_find(const char *buf, size_t len, const char *key,
                     json_member_t *m) {
  json_iter_t it;
  json_member_t cur;
  int found = 0, rc;

  json_iter_init(&it, buf, len);
  while ((rc = json_next(&it, &cur)) == 1) {
    if (!slice_is(cur.key, cur.key_len, key))
      continue;
    if (found)
      return -1; /* duplicate */
    found = 1;
    *m = cur;
  }
  if (rc < 0)
    return -1;
  return found;
}

/*
 * Read -?[0-9]+ over exactly the slice. Rejects a leading '+', leading
 * whitespace, leading zeros, trailing junk and overflow. LLONG_MIN is one
 * short of representable here and is rejected as overflow; no NumericDate or
 * user id reaches it.
 */
static int json_int(const char *s, size_t len, long long *out) {
  size_t i = 0;
  int neg = 0;
  unsigned long long acc = 0;

  if (i < len && s[i] == '-') {
    neg = 1;
    i++;
  }
  if (i == len)
    return -1;
  if (s[i] == '0' && len - i > 1)
    return -1;

  for (; i < len; i++) {
    if (s[i] < '0' || s[i] > '9')
      return -1;
    unsigned d = (unsigned)(s[i] - '0');
    if (acc > (unsigned long long)LLONG_MAX / 10)
      return -1;
    acc *= 10;
    if (acc > (unsigned long long)LLONG_MAX - d)
      return -1;
    acc += d;
  }
  *out = neg ? -(long long)acc : (long long)acc;
  return 0;
}

/*
 * #47's allowlist: [A-Za-z0-9_-], 1 to 15 characters. Case is not folded here,
 * because folding is the account layer's job; this decides only what is safe
 * to place inside a JSON string with no escaper.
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

/* HMAC-SHA256 into mac[JWT_SIG_LEN]. Returns 0 on success. This and the
 * CRYPTO_memcmp below are the whole of what is duplicated rather than reused
 * from libtetrissh, and the whole of what buys this file its portability. */
static int hmac_sha256(unsigned char mac[JWT_SIG_LEN],
                       const unsigned char *secret, size_t secret_len,
                       const void *msg, size_t msg_len) {
  unsigned int mac_len = 0;
  if (HMAC(EVP_sha256(), secret, (int)secret_len, (const unsigned char *)msg,
           msg_len, mac, &mac_len) == NULL)
    return -1;
  return mac_len == JWT_SIG_LEN ? 0 : -1;
}

/* A secret this file will use. Bounded above only because OpenSSL's HMAC()
 * takes an int length. */
static int secret_ok(const unsigned char *secret, size_t secret_len) {
  return secret != NULL && secret_len >= JWT_SECRET_MIN_LEN &&
         secret_len <= (size_t)INT_MAX;
}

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
  if (!name_ok(name, strlen(name)))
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
        if (slice_is(cur.key, cur.key_len, "typ")) {
          if (typ_seen++)
            return JWT_E_ALG;
          continue; /* s5.1 makes typ advisory; we do not read its value */
        }
        if (!slice_is(cur.key, cur.key_len, "alg"))
          return JWT_E_ALG;
        if (alg_seen++)
          return JWT_E_ALG;
        if (cur.kind != JSON_STRING || !slice_is(cur.val, cur.val_len, "HS256"))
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
    if (rc == 0 || m.kind != JSON_STRING || !name_ok(m.val, m.val_len))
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
