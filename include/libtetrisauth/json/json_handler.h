#ifndef LIBTETRISAUTH_JSON_HANDLER_H
#define LIBTETRISAUTH_JSON_HANDLER_H

/* ====================================================================== *
 * json_handler.h - the JSON layer: no writer, no parser                   *
 *                                                                         *
 * There is no JSON writer anywhere in libtetrisauth. Emit is one snprintf  *
 * over a fixed format with no escaper, and it lives at its call site in    *
 * jwt_mint(). What is here is the read side: a single-pass walk that hands *
 * back each top-level member as a pair of slices into the caller's buffer  *
 * and never builds a value model.                                          *
 *                                                                          *
 * Four properties, each chosen rather than fallen into:                     *
 *                                                                           *
 *  - NESTING IS REJECTED OUTRIGHT. A '{' or '[' where a value belongs fails. *
 *    The shapes we accept are flat and known, and refusing nesting removes   *
 *    the recursion, the depth limit that would otherwise be needed, and      *
 *    attacker-controlled stack growth as a category. One branch, and it is   *
 *    the largest safety win in the design.                                   *
 *  - STRING SLICES COME BACK STILL ESCAPED and are never unescaped. There is  *
 *    no unescaper in this pair. A JWT's name claim is checked against #47's   *
 *    allowlist and '\' is not in it, so an escaped name is a rejection rather *
 *    than a decode. The entire escape-decoding surface, which is where        *
 *    hand-rolled JSON readers historically go wrong, does not exist. The walk *
 *    understands '\' only well enough not to mistake \" for a closing quote.  *
 *  - DUPLICATE KEYS REJECT THE OBJECT. RFC 7519 leaves duplicate member       *
 *    behaviour to the parser, and "last one wins" is how a smuggled claim     *
 *    gets past a check that read the first one. Detection covers the keys     *
 *    that are actually read, which is every key that can change an outcome.   *
 *    The walk is already one pass, so counting hits is free.                  *
 *  - INTEGERS GO THROUGH json_int, NOT strtol. The slice is not               *
 *    NUL-terminated, and strtol would accept leading whitespace and a leading *
 *    '+' and stop silently at the first junk character.                       *
 *                                                                             *
 * NOT A GENERAL JSON READER, AND MUST NOT BECOME ONE. It is shaped around the  *
 * two flat objects a JWT has: no nesting, no arrays, no floats, no escapes, no *
 * allocation. RFC 7519 s2 permits non-integer NumericDate values, so a         *
 * conformant "exp":1.5 from some other issuer is rejected here - libtetrisauth *
 * accepts only tokens shaped like the ones it mints. Widening any of that to   *
 * serve a second caller is how this becomes the attack surface it was written  *
 * to avoid. #53 s3.                                                            *
 * ====================================================================== */

#include <stddef.h>

/*
 * #47's username cap: 15 characters plus the NUL, which is why
 * jwt_claims_t.name is char[16].
 */
#define AUTH_NAME_MAX 15

typedef enum {
  JSON_STRING, /* slice excludes the quotes and is still escaped   */
  JSON_BARE    /* a bare token; only json_int() validates its text */
} json_kind_t;

/* One top-level member, as two slices into the buffer being walked. Nothing is
 * copied and nothing is NUL-terminated. */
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

/* Point a walker at a buffer. Three fields, no parsing yet. */
void json_iter_init(json_iter_t *it, const char *buf, size_t len);

/*
 * The walker, and the heart of the reader. Each call yields the next top-level
 * "key": value pair. Returns 1 for a member, 0 at the closing brace, and -1 for
 * anything malformed: a missing comma, a trailing comma, an unterminated
 * string, trailing bytes, and in particular a '{' or '[' where a value belongs.
 */
int json_next(json_iter_t *it, json_member_t *m);

/*
 * Walk the whole object looking for one key. Returns 1 found with *m filled,
 * 0 absent, or -1 if the object is malformed OR the key appears twice.
 *
 * The duplicate rejection is the part that matters: "last one wins" is how a
 * smuggled claim slips past a check that read the first copy.
 */
int json_find(const char *buf, size_t len, const char *key, json_member_t *m);

/* Does this slice equal this literal. Used for key names and for fixed values
 * like "HS256". Nothing is unescaped on either side, so an escaped spelling of
 * a key simply is not that key. */
int json_slice_is(const char *s, size_t len, const char *lit);

/*
 * Read -?[0-9]+ over exactly the slice.
 *
 * It exists because the slice is not NUL-terminated, and because strtol would
 * accept leading whitespace and a leading '+' and would stop silently at the
 * first junk character. This rejects those, plus leading zeros, trailing junk
 * and overflow.
 */
int json_int(const char *s, size_t len, long long *out);

/*
 * Is this #47's allowlist: [A-Za-z0-9_-], 1 to AUTH_NAME_MAX characters.
 *
 * Not a JSON rule, and it sits here because it is the rule that makes the
 * escaper-free emitter safe: no character in that set needs escaping, so a
 * caller that validates with this can format a name straight into a JSON
 * string. Widen the allowlist and the emitters that trust it start producing
 * malformed JSON, which is why jwt_mint() re-checks rather than trusting its
 * caller.
 *
 * Case is not folded here; folding is the account layer's job.
 */
int auth_name_ok(const char *s, size_t len);

#endif /* LIBTETRISAUTH_JSON_HANDLER_H */
