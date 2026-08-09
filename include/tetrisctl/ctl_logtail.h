#ifndef TETRISCTL_CTL_LOGTAIL_H
#define TETRISCTL_CTL_LOGTAIL_H

/**
 * @file ctl_logtail.h
 * @brief A live tail of the tetrisd log file, for tetrisctl's dashboard.
 *
 * Reads var/log/tetrisd.log (or whatever the log_path rc key names) directly
 * off disk, rather than through tetrisd or tetrislogd, so the pane keeps
 * working when either is down - which is exactly when an operator most wants
 * it (issue #79).
 *
 * No ncurses, no daemon, no socket: opening this needs only a path, which is
 * what makes it testable headless (tests/test_ctl_logtail.c).
 */

#include <stdbool.h>

/** Lines kept in the ring. Fixed rather than sized to the pane: the pane
 * only ever renders the tail of this, and a fixed cap bounds memory and the
 * per-poll copy regardless of terminal size. */
#define LOGTAIL_RING_LINES 200

/** One line, truncated to fit if longer. logging-policy.md's records are one
 * line each and none of them approach this. */
#define LOGTAIL_LINE_LEN 256

typedef struct ctl_logtail ctl_logtail_t;

/**
 * Opens a tailer for path. Does not require the file to exist yet - a
 * missing file is a state polled for (see ctl_logtail_missing()), not an
 * open-time error, because the log may not have been written before
 * tetrisctl starts.
 *
 * @param path  The log file to tail.
 * @returns  A new tailer, or NULL only on allocation failure.
 */
ctl_logtail_t *ctl_logtail_open(const char *path);

/**
 * Polls for newly appended, complete lines and folds them into the ring.
 *
 * Safe to call as often as the caller likes; nothing here blocks or does
 * more than one bounded read. Detects both truncation (the same file,
 * shrunk) and rotation (a different file now at the same path, by inode
 * identity - an already-open fd does not otherwise notice a rename) and
 * reopens by path from the start either way. A file that is still missing,
 * or has gone missing, is retried on every call rather than treated as
 * permanent.
 *
 * @param t  The tailer.
 */
void ctl_logtail_poll(ctl_logtail_t *t);

/**
 * Whether the file was unopenable as of the last poll.
 *
 * The ring still holds whatever was read before that - a pane rendering this
 * should say the file is missing, not blank the lines it already has.
 */
bool ctl_logtail_missing(const ctl_logtail_t *t);

/**
 * The current tail, oldest kept line first.
 *
 * @param t    The tailer.
 * @param out  Receives up to `max` pointers into the tailer's own storage,
 *             valid until the next ctl_logtail_poll() or ctl_logtail_close().
 * @param max  Capacity of out.
 * @returns  The number of pointers written.
 */
int ctl_logtail_lines(const ctl_logtail_t *t, const char *out[], int max);

/** Closes t and frees it. NULL is safe. */
void ctl_logtail_close(ctl_logtail_t *t);

#endif /* TETRISCTL_CTL_LOGTAIL_H */
