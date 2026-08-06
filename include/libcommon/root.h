#ifndef LIBCOMMON_ROOT_H
#define LIBCOMMON_ROOT_H

/*
 * root.h - where the project root is, worked out once, validated.
 *
 * The decision is docs/adr/0003-resolving-the-project-root.md; what is here is
 * the surface. Every path tetriSH opens is meant to be resolved through this,
 * so that a relative value in .tetrishrc means "relative to the project root"
 * rather than "relative to however this process happened to be started".
 *
 * WHY VALIDATION IS THE POINT, and not the walk. The old resolve_root() in
 * src/tetrisd/tetrisd.c takes the first candidate that produces a string, so a
 * wrong root succeeds silently and is then exported to every session child.
 * ADR 0003 finding 1 has the details: its middle step reads /proc/self/exe,
 * there is no /proc on darwin, and this project builds and runs on darwin only
 * - so every run this project has ever done took the "." fallback and called
 * it a resolution. A candidate here is accepted only if it actually contains
 * sample.tetrishrc, which is tracked in git and therefore present in every
 * checkout.
 *
 * PARTIAL. #60 also specifies exported rc key tables, one validator per
 * namespace, warn_unused_result on both loaders, and readers that refuse to
 * start on a missing file. None of that is here. This file is the piece
 * libtetrisauth's entry point needed in order to find <root>/.tetrishrc and
 * <root>/auth/jwt_secret at all (#55, phase 4e), landed on its own so that the
 * session's degrade-rather-than-die behaviour has something correct to stand
 * on. The rest of #60 - including migrating src/tetrisd/tetrisd.c,
 * src/tetrislogd/main.c and src/libcommon/logmsg.c off their own resolutions -
 * is still to do, and until it is, those three readers keep resolving their
 * own way.
 */

#include <stddef.h>

#include "libcommon/rc.h"

/*
 * The project root: absolute, validated, and the same answer every time.
 *
 * $TETRISD_ROOT if it is set and non-empty, else the parent of this
 * executable's directory, else the working directory. Each candidate is made
 * absolute with realpath() and accepted only if it holds sample.tetrishrc.
 *
 * Returns NULL when nothing validates, and A SET-BUT-INVALID $TETRISD_ROOT IS
 * A HARD FAILURE rather than a fall-through to the next candidate: a human set
 * it deliberately, and quietly using a different directory than the one they
 * named is the silent-wrong-answer this function exists to remove.
 *
 * The caller decides what NULL costs. A binary with a startup refuses to
 * start; bin/session cannot, because it is already serving a client, so it
 * fails LOGIN and REGISTER with 500 and leaves GUEST and gameplay alone (#60
 * decision 3).
 *
 * ONLY A SUCCESSFUL ANSWER IS CACHED. Re-resolving costs two stat()s, and
 * caching a failure would mean a session that started before the operator
 * fixed the root could never recover - the same rule #58 applies to the JWT
 * secret, for the same reason.
 */
const char *tetrish_root(void);

/*
 * Write <root>/rel into buf, or rel itself when rel is already absolute.
 *
 * Returns 0, or -1 when the root is unresolvable or the joined path does not
 * fit cap. On -1 buf is left NUL-terminated and empty, so a caller that
 * ignores the return value opens "" and fails, rather than opening whatever
 * was on the stack.
 */
int tetrish_path(char *buf, size_t cap, const char *rel);

/*
 * rc_load() against <root>/.tetrishrc. Returns the directive count, or -1 when
 * the root is unresolvable or the file could not be opened.
 *
 * The -1 is the whole reason this exists rather than each reader joining the
 * path itself: ADR 0003 finding 3 is that a missing rc file and a file with
 * nothing to say are indistinguishable to a caller of rc_load(), so a reader
 * pointed at the wrong path applies zero directives, keeps every default, and
 * runs to completion looking healthy on a configuration nobody wrote.
 */
int rc_load_root(rc_directive_fn fn, void *ctx);

#endif /* LIBCOMMON_ROOT_H */
