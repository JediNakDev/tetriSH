/*
 * b64url.c - base64url, RFC 4648 s5, unpadded.
 *
 * Contract and the reasoning behind it in include/libtetrisauth/b64url.h.
 * Nothing here depends on OpenSSL, on the rest of libtetrisauth, or on
 * anything but <stddef.h>.
 */

#include "libtetrisauth/b64url.h"

/* The alphabet: A-Z, a-z, 0-9, '-', '_'. Encoding is a lookup - take a 6-bit
 * value 0..63, index in, get the character. */
static const char B64_ENC[64] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";

/*
 * The reverse, one entry per possible byte value: index it with a character
 * and get that character's 6-bit value back, or -1 if the character is not in
 * the alphabet.
 *
 * 256 entries rather than a handful of range checks, because that makes RFC
 * 4648 s3.3 strictness structural. '+' and '/' are base64 but not base64url,
 * '=' is padding this file never emits, and space, CR and LF are the
 * whitespace RFC 7515 forbids. Every one of them lands on -1 and is rejected
 * because it was never put in the table, not because someone remembered to
 * check for it.
 *
 * Reading the rows: 0x20 carries '-'=62 alone; 0x30 starts '0'=52; 0x40 opens
 * on '@'=-1 then 'A'=0, 'B'=1 and on; 0x50 ends 'Z'=25 and carries '_'=63;
 * 0x60 starts 'a'=26. Every other slot is -1.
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

int b64url_decoded_len(size_t in_len) {
  size_t rem = in_len % 4;
  if (rem == 1)
    return -1;
  return (int)(in_len / 4 * 3 + (rem == 0 ? 0 : rem - 1));
}

int b64url_decode(unsigned char *out, size_t out_cap, const char *in,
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

int b64url_encode(char *out, size_t out_cap, const unsigned char *in,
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
