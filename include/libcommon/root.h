#ifndef LIBCOMMON_ROOT_H
#define LIBCOMMON_ROOT_H

/**
 * @file root.h
 * @brief Where the project root is, resolved once per process.
 *
 * Called by anything that opens a path tetriSH ships: .tetrishrc, auth/, var/.
 * ADR 0003 is the decision. Before it, correctness rested on the working
 * directory a process inherited - bin/session read a bare relative RC_PATH and
 * passed "." for its root, so a daemon started from the wrong directory kept
 * every built-in default, reported nothing, and failed later on something
 * unrelated.
 *
 * Resolution order: $TETRISD_ROOT, then this executable's directory, then its
 * parent, then the working directory. Each candidate is made absolute and
 * accepted only if it contains sample.tetrishrc. An explicitly set
 * $TETRISD_ROOT that fails that check is a hard error rather than a
 * fall-through, because a human set it deliberately.
 */

#include "libcommon/rc.h"

#include <stddef.h>

/**
 * The project root: absolute, validated, and cached after the first call.
 *
 * @returns The root, or NULL when no candidate contained sample.tetrishrc
 *          (message on stderr). A caller that can refuse to start should;
 *          bin/session must degrade instead, because a guest reaching a
 *          playable game with the database absent is #52's invariant A.
 */
const char *tetrish_root(void);

/**
 * Resolves rel against the project root.
 *
 * @param buf  Receives the absolute path.
 * @param cap  Capacity of buf.
 * @param rel  Relative path; an absolute one is copied through unchanged.
 * @returns 0 on success, -1 if the root is unknown or the result would not
 *          fit.
 */
int tetrish_path(char *buf, size_t cap, const char *rel)
    __attribute__((warn_unused_result));

/**
 * rc_bind() against <root>/.tetrishrc.
 *
 * The form every reader of the shared rc file should use: it is the one that
 * cannot silently read a different file than its neighbours.
 *
 * @param keys          Table of recognised keys.
 * @param nkeys         Entries in keys.
 * @param dst           Destination struct, seeded with defaults by the caller.
 * @param owned_prefix  Namespace this reader owns, or NULL. See rc_bind().
 * @param defect        Receives the first bad directive, or NULL.
 * @returns rc_bind()'s directive count, or one of its RC_E_* values;
 *          RC_E_OPEN also covers an unresolvable root.
 */
int rc_bind_root(const rc_key_t *keys, size_t nkeys, void *dst,
                 const char *owned_prefix, rc_defect_t *defect)
    __attribute__((warn_unused_result));

#endif /* LIBCOMMON_ROOT_H */
