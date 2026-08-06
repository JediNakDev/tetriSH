#ifndef LIBTETRISDB_SOCKET_H
#define LIBTETRISDB_SOCKET_H

/*
 * conn.h - one connection to the shared SocketRunner, for a caller that needs
 * an answer.
 *
 * This is the opposite contract to pipe.h's, in the same library and
 * deliberately not behind the same type. tdb_t is "the daemon's database": a
 * PipeRunner child, a lossy queue, a worker thread, never blocks, never fails
 * loudly, drops rather than stalls. That is correct for logging and wrong for
 * a login, because a dropped login has no rendering for a user sitting in a
 * modal screen.
 *
 * tdb_socket_t is ONE CONNECTION, opened when a statement is ready and closed
 * when the exchange resolves, in a process that also has a game to run. It
 * blocks, it fails loudly, and it answers within a deadline.
 *
 * Rejected: one handle with a mode flag. Every sentence in pipe.h about
 * blocking, failure and threading would become conditional on how the handle
 * was built, and that header's present value is that those sentences are flat
 * statements. Also rejected: a separate library, which would duplicate the
 * marker reader for no gain - the two share the wire mechanics internally
 * (src/libtetrisdb/wire.c) and nothing publicly.
 *
 *
 * IT BLOCKS, AND THE DEADLINE IS WHY THAT IS SAFE
 *
 * The only caller is libtetrisauth, in a session process serving exactly one
 * client who is waiting on a login screen for this answer, so there is nothing
 * to do meanwhile and no event loop to keep alive. What makes blocking safe is
 * not the caller's discipline but the deadline: a connection queued behind a
 * full --sessions pool waits INDEFINITELY AND SILENTLY for <<READY>> - no
 * error, no greeting, nothing to poll for - and the deadline is what turns
 * that invisible hang into an ordinary error return.
 *
 * The deadline starts at tdb_socket_open() and covers connect, the greeting and
 * every subsequent statement on the connection. It lives here rather than in
 * the caller because it has to cover the connect and the greeting, which the
 * caller cannot see. A caller's retry loop therefore cannot outrun it: the
 * next exec returns TDB_TIMEOUT whether or not the caller was counting.
 *
 * Rejected: a pollable fd plus a pump function, and a worker thread with a
 * self-pipe. Both keep an event loop alive better than this does. Both were
 * rejected because the caller's caller is another dev's session loop: the
 * pollable-fd shape puts a third fd, a state machine and a deadline into it,
 * and the thread shape adds a thread to a strictly single-threaded process
 * while making abandonment at the deadline genuinely hard, since a thread
 * parked in read() on a dead runner cannot be cleanly reclaimed.
 *
 *
 * ONE STATEMENT PER CALL, AND RETRY IS THE CALLER'S
 *
 * tdb_socket_exec() sends one statement and returns one outcome. A transaction
 * is four ordinary statements in order on one connection ("set transaction
 * read write;", the work, "commit;"), and needs nothing from this API: a
 * connection is owned by one operation in one process, so no one else's
 * statement can interleave into an open transaction.
 *
 * The backoff-and-resubmit loop for TDB_RETRY lives in the caller, because the
 * sequence that needs it branches on a value only the caller can read (the row
 * count of an existence check). Rejected: this library owning the retry via a
 * caller-supplied callback - it guarantees nobody forgets, at the price of
 * inverting the caller's logic into a callback in another file.
 *
 * TDB_RETRY IS NOT AN ERROR AND MUST NOT BE FOLDED INTO ONE. It means the
 * transaction was aborted to break a deadlock; nothing is wrong with the
 * statement. A caller that treats it as a failure silently drops writes, which
 * is invariant 3 of db/docs/c-daemon-integration.md and the reason it is a
 * distinct enumerator rather than a flavour of TDB_ERROR.
 *
 * Full reasoning: issue #44.
 */

#include <limits.h>
#include <stddef.h>

/* One connection: the socket, its line buffer, and the deadline. Opaque, and
 * owned by ONE thread in ONE process for its whole life - the protocol has no
 * request ids, so two writers would interleave on the wire. */
typedef struct tdb_socket tdb_socket_t;

/* How to reach the runner. Fixed buffer so an rc-file overlay can rewrite the
 * path in place, matching tdb_opts_t. */
typedef struct {
    char sock[PATH_MAX]; /* SocketRunner's unix socket (the db_ipc rc key) */
    int  timeout_ms;     /* whole-exchange deadline; 0 = the 2000 ms default */
} tdb_socket_opts_t;

/*
 * Seed *opts with the built-in defaults: var/run/tetrisdb.sock and 2000 ms.
 *
 * The path is relative, exactly as tdb_opts_default()'s jar is: resolving it
 * against the project root is the caller's job, because only the caller knows
 * where its root is. Always call this before overlaying rc-file values, so a
 * key the file omits still has a usable value.
 */
void tdb_socket_opts_default(tdb_socket_opts_t *opts);

/*
 * The outcome of one statement.
 *
 * TDB_TIMEOUT and TDB_IO are TERMINAL FOR THE CONNECTION: the exchange was
 * abandoned mid-response, so the next statement's reply cannot be told from
 * this one's leftovers. Once either is returned, every later tdb_socket_exec()
 * on that connection returns the same value without touching the socket, and
 * the only thing left to do is tdb_socket_close().
 */
typedef enum {
    TDB_OK = 0,  /* <<END ok>>: the statement succeeded              */
    TDB_RETRY,   /* <<END retry>>: deadlock victim, resubmit it      */
    TDB_ERROR,   /* <<END error>>: the statement is wrong; do not retry */
    TDB_TIMEOUT, /* the deadline passed with the exchange unfinished */
    TDB_IO       /* the runner died, or the socket broke             */
} tdb_status_t;

/*
 * Connect to the runner and consume its "<<READY>>" greeting, or fail.
 *
 * Returns NULL on any failure (message on stderr), leaving no fd behind. The
 * caller is not told which failure it was, on purpose: a missing socket, a
 * refused connect and an expired deadline are one thing to the only caller
 * ("the account service is unreachable"), and distinguishing them would put a
 * second error vocabulary next to tdb_status_t for no decision it can make.
 *
 * THIS IS WHERE THE CLOCK STARTS. opts->timeout_ms bounds everything from here
 * to tdb_socket_close(), not each statement separately.
 *
 * PER-OPERATION LIFETIME. Open when a statement is ready, close when the
 * exchange resolves. Never hold one across a wait for client input and never
 * for the rest of a round: a connection is one of the runner's --sessions
 * slots, and holding it idle queues somebody else's login behind it.
 */
tdb_socket_t *tdb_socket_open(const tdb_socket_opts_t *opts);

/*
 * Send one statement (ending in ';') and read its whole response.
 *
 * The response body - everything the statement printed above its marker line -
 * is copied into body, NUL-terminated and truncated to cap; body may be NULL
 * if only the outcome matters. The lines are kept as lines, because a select
 * reply's row structure is what tdb_row_fields() reads.
 *
 * The body of a failure carries the runner's error text, whose format is
 * explicitly not a stable contract (db/docs/c-daemon-integration.md section 4).
 * Branch on the return value, log the body.
 *
 * A statement containing a newline is refused as TDB_ERROR without being sent.
 * The wire is one statement per line, so a newline would submit a second
 * statement whose response nobody reads, leaving every later reply on this
 * connection off by one. Quoting is tdb_quote()'s job and stops this at the
 * only place text arrives from outside; this is the backstop that keeps a
 * caller-built statement from silently desynchronising the connection.
 */
tdb_status_t tdb_socket_exec(tdb_socket_t *c, const char *sql, char *body,
                           size_t cap);

/*
 * Close the connection and free the handle. Safe to call with NULL, and safe
 * on a connection that has already failed.
 *
 * Closing is the documented way to end a session: the runner rolls back any
 * transaction left open and releases its page locks, so a caller that gives up
 * mid-transaction cannot wedge anyone else. There is deliberately no
 * "rollback and reuse" - the connection is the transaction's scope.
 */
void tdb_socket_close(tdb_socket_t *c);

/*
 * The rows in a select reply's body: how many, and the fields of one.
 *
 * A select prints a tab-separated header line, a line of dashes, one
 * tab-separated line per row, a blank line, then " N rows."
 * (db/src/java/simpledb/execution/Query.java:102-123) - wrapped in the
 * parser's own narration, which these read past. Strings print raw - unpadded,
 * unquoted - so a TAB inside a stored value shifts every field after it, which
 * is why the username charset excludes TAB and the digest is hex.
 *
 * This lives here rather than in the caller because the layout is a property
 * of the wire, and the wire is this library's job for the same reason the
 * <<END ...>> scan is. It is not a result-set API: no allocation, no types, no
 * cursor. The only read in the system is one row of one table, and a general
 * row layer can be added above this library the day a second one appears.
 */

/*
 * Rows in body, or -1 if body carries no complete table - an error message, or
 * a reply cut short by an undersized buffer.
 *
 * Zero rows and -1 are different answers and must stay so: the first is "no
 * such user", the second is "this is not an answer". The distinction is what
 * keeps a truncated read from being reported as an empty result, which would
 * refuse a login for an account that exists.
 *
 * An insert's reply also carries a table (SimpleDB prints the number of rows
 * it inserted the same way), so a non-negative return means "this body has a
 * table in it", not "this was a select".
 */
int tdb_row_count(const char *body);

/*
 * The fields of row (0-based) as pointers into body with lengths - nothing is
 * copied, nothing is NUL-terminated, and body must outlive the use of f.
 *
 * Returns the number of fields the row actually has, having filled at most max
 * of them, or -1 if body is not a select reply or row is out of range. A
 * return larger than max means the row had more fields than the caller made
 * room for, which is a schema disagreement rather than a truncation to
 * tolerate: FIELDS ARE POSITIONAL, so a caller that ignores the count reads a
 * salt as a digest with nothing anywhere reporting it.
 */
int tdb_row_fields(const char *body, int row, const char *f[], size_t len[],
                   int max);

#endif /* LIBTETRISDB_SOCKET_H */
