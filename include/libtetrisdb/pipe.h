#ifndef LIBTETRISDB_PIPE_H
#define LIBTETRISDB_PIPE_H

/*
 * pipe.h - a SimpleDB table a daemon owns outright, written best-effort.
 *
 * SimpleDB (db/) is a Java library with no server, so reaching it from C means
 * running a runner process and speaking a line-oriented request/response
 * protocol to it. This module runs simpledb.PipeRunner as a CHILD, over its
 * stdin/stdout, and is that child, its pipes, and the single thread allowed to
 * touch them, behind an interface whose whole surface is "hand me a
 * statement".
 *
 * IT NEVER BLOCKS, NEVER FAILS LOUDLY, AND CANNOT READ. If you need an answer
 * rather than a best-effort write, this is the wrong header: libtetrisdb/socket.h
 * is one connection to the shared SocketRunner, blocking, with a deadline and a
 * readable result. The two share the wire and nothing else.
 *
 * Two constraints from db/docs/c-daemon-integration.md are not style
 * preferences but correctness requirements, and both are met here rather than
 * by every caller remembering them:
 *
 *   1. Exactly one thread may drive the pipe. The protocol has no request ids,
 *      so two threads writing statements would interleave on the wire, and
 *      SimpleDB has no locking layer to make concurrent execution safe either.
 *      tdb_submit() is therefore a queue push, callable from any thread, and a
 *      private worker thread is the only thing that ever sees the pipe.
 *
 *   2. A table is owned by exactly one daemon process. Each PipeRunner caches
 *      pages in its own private BufferPool with no cross-process invalidation,
 *      so a table written here must never be read or written by another
 *      process while this handle is alive. tetrislogd owns "log" on that
 *      basis; nothing else may touch it.
 *
 * The submit path inherits libcommon/logmsg.h's contract: it never blocks and
 * never fails loudly. A wedged child or a full queue costs dropped statements
 * (counted, see tdb_dropped()), never a stalled caller - a daemon must not
 * stop serving because its database is slow.
 */

#include <limits.h>
#include <stddef.h>

/* One connection: a PipeRunner child, its pipes, the queue, and the worker
 * thread. Opaque - every field is owned by the worker or the queue lock. */
typedef struct tdb tdb_t;

/* How to reach SimpleDB. Fixed buffers so an rc-file overlay can rewrite a
 * field in place, matching logd_opts_t. */
typedef struct {
    char   dir[PATH_MAX];      /* directory holding catalog.txt and *.dat */
    char   jar[PATH_MAX];      /* simpledb.jar to put on the classpath */
    char   java[PATH_MAX];     /* java binary, resolved through PATH */
    size_t queue_cap;          /* pending statements before dropping; 0 = default */
} tdb_opts_t;

/*
 * Seed *opts with the built-in defaults (db/dist/simpledb.jar, "java", a
 * 256-deep queue). Always call this before overlaying rc-file values, so a
 * field the file omits still has a usable value.
 *
 * dir is deliberately left empty: two daemons accepting one built-in
 * directory would share a catalog and eventually a .dat, which is the
 * corruption invariant 2 exists to prevent. The caller must name its own
 * directory, and tdb_ensure_table()/tdb_start() fail loudly if it does not.
 */
void tdb_opts_default(tdb_opts_t *opts);

/*
 * Spawn the PipeRunner child, wait for its startup handshake, and start the
 * worker thread. Returns NULL on failure (message on stderr), in which case
 * no child is left behind.
 *
 * Blocks until the child reports readiness, which costs a JVM startup - do
 * this once, during daemon startup, not per statement.
 *
 * probe, if non-NULL, is one statement run synchronously between the
 * handshake and the worker's first breath, with its response text copied into
 * body. It is the only way to see a statement's output, and it is safe
 * precisely because no other thread can be using the pipe yet: a daemon that
 * needs to read the table it is about to write (a sequence counter, a
 * high-water mark) does it here, once, and never races the worker. Passing a
 * statement whose output matters after startup is not supported by design.
 */
tdb_t *tdb_start(const tdb_opts_t *opts, const char *probe, char *body,
                 size_t body_cap);

/*
 * Queue one SQL statement (ending in ';') for execution. Callable from any
 * thread; the statement is copied, so sql may be a stack buffer.
 *
 * Returns 0 if the statement was queued, -1 if it was dropped because the
 * queue was full or the connection is shutting down. Callers are expected to
 * ignore the result for best-effort writes and check tdb_dropped() at exit.
 */
int tdb_submit(tdb_t *db, const char *sql);

/* Statements dropped since tdb_start(): queue full, or submitted during
 * shutdown. Non-zero means the table is missing records. */
unsigned long tdb_dropped(tdb_t *db);

/* Statements the child reported as failed (<<END error>>) since tdb_start().
 * Non-zero means SQL was rejected - a schema mismatch or a malformed
 * statement - and is worth reporting even though nothing blocked on it. */
unsigned long tdb_errors(tdb_t *db);

/*
 * Drain whatever is already queued, shut the child down cleanly by closing
 * its stdin, reap it, and free the handle. Safe to call with NULL.
 *
 * Closing stdin is the only shutdown THIS CHILD offers that flushes dirty
 * pages: PipeRunner flushes and exits 0 on EOF and installs no shutdown hook,
 * so signalling it instead loses whatever has not been written. That is a fact
 * about this transport and NOT about SimpleDB - SocketRunner does flush on
 * SIGTERM, from a shutdown hook. An earlier version of this comment said "the
 * only shutdown path that flushes dirty pages" without that scope, and both
 * ADR 0001 and ADR 0002 recorded it as a claim to correct here.
 *
 * The final counters are written to dropped and errors (either may be NULL),
 * because the handle is gone by the time this returns and the drain itself
 * can add to both.
 *
 * Blocks for as long as the drain takes, so call it from the daemon's exit
 * path, not from a signal handler.
 */
void tdb_stop(tdb_t *db, unsigned long *dropped, unsigned long *errors);

#endif /* LIBTETRISDB_PIPE_H */
