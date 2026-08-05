#ifndef LIBTETRISAUTH_JWT_HELPER_B64URL_H
#define LIBTETRISAUTH_JWT_HELPER_B64URL_H

/*
 * b64url.h - base64url, RFC 4648 s5, unpadded. Hand-rolled and table-driven in
 * both directions, with no OpenSSL involvement at all.
 *
 * BESIDE ITS .c AND NOT IN include/, for the reason src/libtetrissh/common.h
 * is: jwt.c is the only consumer that exists in this tree and, as far as
 * anything planned goes, always will be. #47 stores salt and digest as hex
 * rather than base64, so nothing else in libtetrisauth wants an encoder, and a
 * public header would advertise a surface with no callers. The directory name
 * is the statement - reach in from tauth.c or secret.c and it is already
 * wrong.
 *
 * #53 rejected this split, arguing one file pair travels to the reuse project
 * more cleanly than two and that base64url is spelling rather than a second
 * job. The repo owner reversed that call. The cost that argument named is
 * still real and is now this file's to state: WHAT TRAVELS IS FOUR FILES, NOT
 * TWO. Copy jwt.c, jwt.h and this pair together, or none of them.
 *
 * WHY NOT OpenSSL. EVP_DecodeUpdate and BIO_f_base64 are not options at all:
 * both treat '-' as a soft end-of-input character, and '-' is a base64url data
 * character. EVP_DecodeBlock would work, but it makes its caller re-pad the
 * segment to a multiple of 4, subtract its own padding count from a return
 * value that is always a multiple of 3, and then walk the segment anyway to
 * reject the whitespace, '+' and '/' it tolerates. Once that walk is written
 * the decode is three lines away, so calling OpenSSL after it is added work
 * rather than saved work - and the padding arithmetic is exactly the kind of
 * invariant a reader has to hold in their head to keep the function correct.
 * Here output length is a pure function of input length. Encode follows decode
 * in the same idiom so that whoever fixes one reads both. #53 s2.
 */

#include <stddef.h>

/*
 * How many bytes a segment of in_len characters decodes to, or -1 if in_len is
 * impossible: an unpadded base64 tail is 4n, 4n+2 or 4n+3 characters and never
 * 4n+1.
 *
 * Separate from the decode so a caller can reject on length BEFORE decoding,
 * which is where jwt_verify()'s "the signature is exactly 32 bytes" rule
 * lives.
 */
int b64url_decoded_len(size_t in_len);

/*
 * Characters to bytes: 4 characters at a time into 3 bytes, then a 2- or
 * 3-character tail. Returns the number of bytes written, or -1 on a character
 * outside the alphabet, an impossible length, an out buffer too small, or a
 * tail whose unused bits are not zero.
 */
int b64url_decode(unsigned char *out, size_t out_cap, const char *in,
                  size_t in_len);

/*
 * Bytes to characters, the mirror image of the decode: 3 bytes into 4
 * characters, then a 1- or 2-byte tail, NUL-terminated and with no '='
 * padding. Returns the number of characters written, or -1 if out_cap cannot
 * hold them plus the terminator.
 */
int b64url_encode(char *out, size_t out_cap, const unsigned char *in,
                  size_t in_len);

#endif /* LIBTETRISAUTH_JWT_HELPER_B64URL_H */
