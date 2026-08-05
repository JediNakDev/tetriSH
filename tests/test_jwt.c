/* Tests for the JWT layer. STUB - no cases yet.
 *
 * Phase 4 (#46, #53, #54). Needs no runner, no socket and no skip path: jwt.c
 * takes its secret as (pointer, length) and its clock as an explicit time_t,
 * which was chosen for exactly this.
 *
 * THIS TARGET IS ALSO AN ARCHITECTURAL ASSERTION. It compiles against
 * src/libtetrisauth/jwt.c and links -lcrypto only, so an
 * #include "libtetrissh/..." in jwt.c stops it linking. The portability claim
 * the whole file rests on is a build failure rather than a review comment.
 *
 * The cases, recorded so they are not re-derived:
 *
 *   - round trip, sub and name byte-identical out;
 *   - a flipped byte in each of the three segments independently, ASSERTING
 *     THE EXACT CODE - a flipped byte in segment 3 must be JWT_E_SIGNATURE, or
 *     the case passes for the wrong reason when a refactor makes it malformed;
 *   - alg confusion, including a `none` token CARRYING A GENUINELY VALID HS256
 *     SIGNATURE over the none header. Build that vector properly or it dies at
 *     the MAC check and stops testing what it was written to test. This is the
 *     single most important case in the file;
 *   - now past exp fails, just before passes, and now == exp FAILS (leeway is
 *     zero and the comparison is "on or after"); a token with no exp at all
 *     fails rather than reading as eternal;
 *   - a payload re-serialized with reordered keys fails. This should pass on
 *     day one rather than catch a bug: #53's shape makes it structurally
 *     unavailable. It is the regression guard for someone restructuring
 *     jwt_verify() later;
 *   - a header with a third parameter fails; a payload with a fifth claim
 *     passes. The asymmetry is RFC-mandated and reads as a bug without a case
 *     on each side;
 *   - jwt_mint() rejects a name containing " or \, because the emitter has no
 *     escaper and is safe only by virtue of #47's allowlist;
 *   - one hardcoded secret/claims/expected-token vector, so a refactor that
 *     silently changes the encoding fails loudly.
 *
 * base64url is static inside jwt.c, so the padding cases are black-box through
 * mint/verify: #47's 1..15 character name range walks the JSON length through
 * every residue mod 3, so three chosen name lengths cover 4n, 4n+2 and 4n+3.
 * If a case genuinely cannot be reached from outside, the escape hatch is
 * #include "jwt.c" here rather than promoting the helpers to the header - the
 * header is the thing that travels.
 *
 * Run from the repo root: make test */
#include <stdio.h>

int main(void)
{
    printf("test_jwt\n");
    printf("  (STUB: no cases yet - see #53 and #54)\n");
    printf("0 test(s), 0 failed\n");
    return 0;
}
