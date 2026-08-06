#ifndef LIBCOMMON_RC_H
#define LIBCOMMON_RC_H

/*
 * rc.h - minimal key=value directive reader, shared by every tetriSH
 * component that reads .tetrishrc for its own configuration.
 *
 * This is deliberately not the shell's line classifier
 * (tetrish/lib/rc_parser.h): that one turns each line into a shell command
 * to run, with PATH= as its one special case. This one turns "key = value"
 * lines into calls to a callback and skips everything else - comments,
 * blank lines, PATH=, bare shell commands - so several independent readers
 * (tetrislogd's own options, libcommon's sender tuning, ...) can share one
 * rc file without stepping on each other's directives or on the shell's.
 */

/* The rc file every tetriSH component reads by default, relative to its
 * working directory. One name, defined once, so "which file did this value
 * come from" always has the same answer across the whole codebase. */
#define RC_PATH ".tetrishrc"

/* Called once per recognised "key=value" line. key and value are trimmed of
 * surrounding whitespace and NUL-terminated. Both point into a buffer that
 * is only valid for the duration of the call - copy anything you need to
 * keep. */
typedef void (*rc_directive_fn)(const char *key, const char *value, void *ctx);

/*
 * Read path line by line, calling fn for every key=value directive found.
 * Returns the number of directives applied, or -1 when path could not be
 * opened.
 *
 * A line is skipped, not an error, if it is blank, starts with '#' (after
 * leading whitespace), has no '=', or has an empty key.
 *
 * A MISSING FILE AND A FILE WITH NOTHING TO SAY ARE DIFFERENT ANSWERS, which
 * is what the return value is for. Several independent readers share this one
 * file, so most directives belong to somebody else and applying none of them
 * is ordinary - but a reader pointed at a path that does not exist applies
 * none of them too, keeps every built-in default, and runs to completion
 * looking healthy on a configuration nobody wrote. That is ADR 0003 finding 3;
 * rc_load_root() in libcommon/root.h is the form that also resolves the path.
 */
int rc_load(const char *path, rc_directive_fn fn, void *ctx);

#endif /* LIBCOMMON_RC_H */
