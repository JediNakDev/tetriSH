#ifndef LIBTETRISDB_WIRE_H
#define LIBTETRISDB_WIRE_H

/*
 * wire.h - the line protocol, over a plain fd, shared by both runners.
 *
 * The protocol is identical for PipeRunner and SocketRunner
 * (db/docs/c-daemon-integration.md section 4), so the line buffer, the
 * <<END ...>> scan and the marker classification are written once here rather
 * than once per transport. Everything above this - a child process and a lossy
 * queue on one side (pipe.h), a connection and a deadline on the other
 * (socket/socket.c) - differs, and deliberately does not meet.
 *
 * THIS HEADER IS WHAT THE TWO PATHS SHARE, AND ALL OF IT. It pulls in
 * libtetrisdb/socket.h for tdb_status_t and nothing else, so a file that
 * includes only this one cannot reach tdb_t, the queue or the child by
 * accident. That is why socket/socket.c includes this and not pipe.h: the query path
 * having no dependency on the logging path is checkable by the compiler
 * instead of being a rule someone has to keep.
 *
 * tdb_status_t is the public enum rather than a private twin because the
 * markers ARE the protocol. A private copy would need a mapping table, and a
 * mapping table can drift.
 */

#include "libtetrisdb/socket.h"

#include <stddef.h>

/* Longest response body kept from a statement. PipeRunner's failures are a
 * line or two and the query path's one row is shorter still, so a short cap
 * costs nothing and bounds a runaway runner's output. */
#define TDB_BODY_MAX 1024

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
    TDB_WIRE_LINE = 1, /* a line was read           */
    TDB_WIRE_EOF = 0,  /* the peer closed cleanly   */
    TDB_WIRE_IO = -1,  /* the fd broke              */
    TDB_WIRE_LATE = -2 /* the deadline passed first */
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

#endif /* LIBTETRISDB_WIRE_H */
