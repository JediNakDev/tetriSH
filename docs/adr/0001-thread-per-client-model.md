# ADR 0001: Thread-per-client + per-room ticker

## Status

Accepted (2026-07-08)

## Context

The handout offers three reference designs for tetrisd: thread-per-client, single-threaded event loop (epoll/kqueue), and master + per-room worker processes.
Expected load is only 10-20 concurrent connections (cohort playtest), and the checkoff includes live Q&A and a 20-minute live extension under time pressure.

## Decision

Reference design 1: one listener, a reader/writer thread pair per client, one ticker thread per active room, plus singleton threads for signals, control plane, garbage routing, and log shipping.

## Consequences

- Blocking I/O everywhere: no non-blocking state machines, straight-line code that is easy to navigate during the live extension.
- Thread count grows linearly with clients (~2N + rooms + 5); trivial at the expected 10-20 client load.
- Requires an explicit lock hierarchy, documented in [0004](0004-lock-hierarchy.md).

## Q&A this answers

"Why threads and not an event loop or per-room processes?" - simplest correct design at our scale; the required IPC depth is exercised by the logger, control plane, and garbage channels instead.
