# ADR 0002: Two threads per client (reader + writer)

## Status

Accepted (2026-07-08)

## Context

STATE frames are server-pushed while the client also sends requests, so one blocking thread per connection cannot both wait on the socket and wait for broadcasts.
Encrypted frames must be written whole; partial-write buffering with non-blocking sockets would reintroduce event-loop complexity.

## Decision

Each accepted connection gets a reader thread (blocks on `session_recv`, feeds the dispatcher) and a writer thread (blocks on the send-queue condvar, drains the queue into `session_send`).

## Consequences

- The writer is the only thread that ever writes to a client socket, so frames are never interleaved or torn.
- Both threads use plain blocking calls; connection teardown must join both.
- ~40 threads at 20 clients - acceptable (see ADR 0001).

## Q&A this answers

"Walk me through the path of a STATE broadcast from the room ticker to the client's terminal." - ticker enqueues under queue_lock, condvar wakes the writer, writer encrypts and writes.
