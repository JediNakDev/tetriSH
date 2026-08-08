#ifndef LIBCOMMON_RC_H
#define LIBCOMMON_RC_H

/**
 * @file rc.h
 * @brief Reading one directive out of .tetrishrc.
 *
 * This is deliberately not the shell's line classifier
 * (tetrish/lib/rc_parser.h): that one turns each line into a shell command to
 * run, with PATH= as its one special case. This one answers "what is X set
 * to", so several independent readers share one rc file without stepping on
 * each other's directives or on the shell's - a line that is not yours is a
 * line you never see.
 *
 * Three getters, one per shape a directive comes in. What a directive MEANS -
 * which bounds, which default, whether absent is a problem, where a relative
 * path hangs off - stays with the reader that has to be right about it.
 *
 * THE FILE IS READ ONCE, on the first call, and every later call answers from
 * that snapshot. This is not an optimisation: it is what stops one process
 * from seeing two different configurations because the file was edited while
 * it was starting up. Call rc_reload() to take a new snapshot - which is what
 * a SIGHUP handler wants, and the only reason a caller needs to know the
 * snapshot exists.
 *
 * Not thread-safe against the FIRST call: take the snapshot before starting
 * threads (every daemon here reads its config in main() before it forks or
 * spawns), and concurrent readers afterwards are fine.
 */

/** The rc file every tetriSH component reads. One name, defined once, so
 * "which file did this value come from" always has the same answer. */
#define RC_PATH ".tetrishrc"

#include <stddef.h>

/**
 * There is no rc file at all, as opposed to a file that does not mention the
 * key. Most readers cannot tell them apart and should not try - a default is a
 * working answer. The login path is the exception: with no file it refuses
 * LOGIN rather than authenticate against settings nobody wrote (#60).
 *
 * POSITIVE on purpose, so the two obvious tests are both right for a reader
 * that has never heard of it: "== 1" means I got a value, and "< 0" means the
 * file said something unusable. A negative value here would make every
 * `if (rc_get_int(...) < 0) refuse();` treat a missing file as a typo.
 */
#define RC_NO_FILE 2

/**
 * Reads one directive as a string, with the caller's default applied.
 *
 * The file is <$TETRISH_ROOT>/.tetrishrc, falling back to the working
 * directory. The root matters because bin/dspawn chdir()s to "/" before exec,
 * so a daemonised reader looking in its cwd finds nothing and runs on defaults
 * nobody wrote. The LAST assignment of a key wins, matching what an operator
 * appending a line to the bottom of the file expects.
 *
 * AN EMPTY VALUE IS NOT A VALUE. "cert_path =" is a line an operator wrote and
 * meant something by, so it reads as -1 rather than as the empty string: a
 * reader that wants to run anyway gets its fallback, and a reader that reports
 * bad configuration has something to report.
 *
 * @param key       Directive name, matched exactly.
 * @param fallback  Written to out whenever the return is not 1. NULL leaves
 *                  out untouched, for a reader that has already seeded it or
 *                  that only wants the return value.
 * @param out       Receives the trimmed value, or fallback.
 * @param cap       sizeof out.
 * @returns 1 when key was found and usable, 0 when the key is absent, -1 when
 *          the value is empty or too long for out, RC_NO_FILE when there is no
 *          rc file.
 */
int rc_get(const char *key, const char *fallback, char *out, size_t cap);

/**
 * Reads one directive as a whole number inside [lo, hi].
 *
 * Whole-string: "30s" is a typo, not the number 30. Both bounds are required,
 * because a directive with no sensible range is a directive whose owner has
 * not decided what it means.
 *
 * @param key  Directive name.
 * @param lo   Smallest accepted value, inclusive.
 * @param hi   Largest accepted value, inclusive.
 * @param out  Written only when 1 is returned, so whatever the caller seeded
 *             it with is the default. May be NULL to validate a key this
 *             reader owns but does not consume.
 * @returns 1 when key was found and usable, 0 when absent, -1 when the value
 *          is not a number in range, RC_NO_FILE when there is no rc file.
 */
int rc_get_int(const char *key, long lo, long hi, int *out)
    __attribute__((warn_unused_result));

/**
 * Reads one directive as on/yes/true/1 or off/no/false/0, case-insensitively.
 *
 * @param key  Directive name.
 * @param out  Written only when 1 is returned, so whatever the caller seeded
 *             it with is the default.
 * @returns 1 when key was found and usable, 0 when absent, -1 when the value
 *          is neither, RC_NO_FILE when there is no rc file.
 */
int rc_get_bool(const char *key, int *out) __attribute__((warn_unused_result));

/**
 * Drops the snapshot, so the next rc_get* call reads the file again.
 *
 * For a SIGHUP reload, and for a test that points TETRISH_ROOT somewhere new
 * mid-process. Not async-signal-safe: set a flag in the handler and call this
 * from the loop, like every other reload step.
 */
void rc_reload(void);

#endif /* LIBCOMMON_RC_H */
