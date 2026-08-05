/*
 * json_handler.c - the read side of libtetrisauth's JSON layer.
 *
 * Contract, the four properties this is built on, and the warning against
 * growing it into a general reader are all in
 * include/libtetrisauth/json/json_handler.h. Read that first.
 *
 * Nothing here allocates, copies, or unescapes. Every value handed back is a
 * (pointer, length) slice into the caller's buffer, which is what lets
 * jwt_verify() compute a MAC over the bytes it received rather than over a
 * re-encoding of them.
 */

#include <limits.h>
#include <string.h>

#include "libtetrisauth/json/json_handler.h"

void json_iter_init(json_iter_t *it, const char *buf, size_t len) {
  it->p = buf;
  it->end = buf + len;
  it->count = 0;
}

/* Advance past spaces, tabs, CR and LF. */
static const char *skip_ws(const char *p, const char *end) {
  while (p < end && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r'))
    p++;
  return p;
}

/* Check that nothing but whitespace follows the closing brace. Trailing bytes
 * are a rejection, not something to stop reading at. */
static int json_end(const char *p, const char *end) {
  return skip_ws(p, end) == end ? 0 : -1;
}

/*
 * Read a quoted string starting at *p, which must be the opening quote, and
 * hand back the slice BETWEEN the quotes, still escaped. On success *p lands
 * just past the closing quote.
 *
 * It understands '\' only well enough not to mistake \" for the end of the
 * string; it never decodes an escape. Raw control characters are rejected.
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

int json_next(json_iter_t *it, json_member_t *m) {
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
    return -1; /* nesting; see the header */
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

int json_slice_is(const char *s, size_t len, const char *lit) {
  return strlen(lit) == len && memcmp(s, lit, len) == 0;
}

int json_find(const char *buf, size_t len, const char *key, json_member_t *m) {
  json_iter_t it;
  json_member_t cur;
  int found = 0, rc;

  json_iter_init(&it, buf, len);
  while ((rc = json_next(&it, &cur)) == 1) {
    if (!json_slice_is(cur.key, cur.key_len, key))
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

/* LLONG_MIN is one short of representable here and is rejected as overflow; no
 * NumericDate or user id reaches it. */
int json_int(const char *s, size_t len, long long *out) {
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

int auth_name_ok(const char *s, size_t len) {
  if (len == 0 || len > AUTH_NAME_MAX)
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
