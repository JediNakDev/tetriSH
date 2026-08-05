#ifndef LIBTETRISDB_INTERNAL_H
#define LIBTETRISDB_INTERNAL_H

/*
 * internal.h - the pieces of libtetrisdb that are not part of its interface.
 *
 * Split out so the child-process protocol (proc.c) can be reasoned about and
 * tested without the queue and worker thread (db.c) around it. Nothing here
 * is visible to callers.
 */

#include "libtetrisdb/conn.h"
#include "libtetrisdb/tetrisdb.h"

#include <stdio.h>
#include <sys/types.h>

/* Longest response body kept from a statement. Only ever shown when a
 * statement fails, and PipeRunner's failures are a line or two, so a short
 * cap costs nothing and bounds a runaway child's output. */
#define TDB_BODY_MAX 1024

/*
 * === The wire, shared by both runners (wire.c) ===
 *
 * The protocol is identical for PipeRunner and SocketRunner
 * (db/docs/c-daemon-integration.md section 4), so the line buffer, the
 * <<END ...>> scan and the marker classification are written once and sit over
 * a plain fd rather than over either transport. tdb_status_t is the public
 * enum for the same reason: the markers ARE the protocol, and inventing a
 * private twin of it here would mean a mapping table that can drift.
 *
 * What is NOT shared is the contract above it: proc.c is fire-and-forget with
 * no deadline, conn.c is blocking with one.
 */

/* Deadlines are absolute milliseconds on a monotonic clock. Only differences
 * are meaningful, so a wall-clock change cannot shorten or extend one. */
#define TDB_NO_DEADLINE (-1)
long long tdb_now_ms(void);

/* Line-buffered reader over one fd. The protocol is line-oriented and the
 * response terminator can only be recognised on a line boundary, so reads are
 * buffered here rather than by each caller. */
typedef struct {
    int    fd;
    char   buf[4096];
    size_t len; /* bytes held in buf */
    size_t pos; /* next unread byte in buf */
} tdb_wire_t;

/* What a read attempt did. Deliberately distinct from tdb_status_t: these are
 * facts about the fd, that one is a fact about a statement. */
enum {
    TDB_WIRE_LINE = 1,  /* a line was read            */
    TDB_WIRE_EOF = 0,   /* the peer closed cleanly    */
    TDB_WIRE_IO = -1,   /* the fd broke               */
    TDB_WIRE_LATE = -2  /* the deadline passed first  */
};

/*
 * Read one '\n'-terminated line into out (NUL-terminated, newline stripped),
 * waiting no longer than deadline (TDB_NO_DEADLINE to wait indefinitely).
 *
 * Returns one of the TDB_WIRE_* values. A line longer than cap is split: the
 * caller sees the first cap-1 bytes as a line and the rest as the next one.
 * That cannot corrupt marker detection, since markers are short and anchored
 * to the start of a line.
 */
int tdb_wire_line(tdb_wire_t *w, char *out, size_t cap, long long deadline);

/* Write every byte, retrying short writes and waiting for room until deadline.
 * Returns 0, TDB_WIRE_IO if the fd broke, or TDB_WIRE_LATE. */
int tdb_wire_write(int fd, const char *data, size_t len, long long deadline);

/*
 * Read one statement's whole response: every line up to and including its
 * "<<END ...>>" marker, with the lines above it accumulated into body
 * (NUL-terminated, truncated to cap; body may be NULL).
 *
 * Returns the marker's meaning, or TDB_IO / TDB_TIMEOUT if the response never
 * arrived. There is no framing beyond the marker, so a caller that stops
 * reading early leaves the next statement's response misaligned - which is why
 * this always reads to the marker and why an abandoned exchange must end the
 * connection rather than continue on it.
 */
tdb_status_t tdb_wire_response(tdb_wire_t *w, char *body, size_t cap,
                               long long deadline);

/* === PipeRunner (proc.c) === */

/* One PipeRunner child and the two pipes to it. */
typedef struct {
    pid_t      pid;   /* child, or -1 when not running               */
    int        in_fd; /* we write statements here -> child stdin     */
    tdb_wire_t out;   /* we read responses here <- child stdout      */
} tdb_proc_t;

/*
 * Fork and exec "java -cp <jar> simpledb.PipeRunner <dir>/catalog.txt", then
 * read the child's startup output until its "<<READY>>" line.
 *
 * Loading the catalog prints a line per table before the handshake, so the
 * ready line is found by scanning, not by reading exactly one line.
 *
 * Returns 0 with *p populated, or -1 (message on stderr) with no child left
 * running.
 */
int tdb_proc_spawn(tdb_proc_t *p, const tdb_opts_t *opts);

/*
 * Send one statement and consume its whole response, up to and including the
 * "<<END ...>>" marker line.
 *
 * Returns 1 if the statement succeeded, 0 if the child reported an error (its
 * body is copied into body, capped at TDB_BODY_MAX), or -1 if the child died
 * or the pipe broke - in which case the caller must stop using *p until it
 * has been respawned.
 */
int tdb_proc_exec(tdb_proc_t *p, const char *sql, char *body, size_t body_cap);

/* Close the child's stdin so it flushes and exits, then reap it. Waits for
 * the child; safe to call on an already-closed proc. */
void tdb_proc_close(tdb_proc_t *p);

/* Kill and reap the child without the clean flush. Only for a child that is
 * already unusable (failed handshake), never for normal shutdown. */
void tdb_proc_kill(tdb_proc_t *p);

#endif /* LIBTETRISDB_INTERNAL_H */
