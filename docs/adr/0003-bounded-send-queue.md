# ADR 0003: Bounded per-client send queue for slow clients

## Status

Accepted (2026-07-08)

## Context

A client that stops reading would eventually make blocking writes stall; the room ticker must never block on any client's socket.
The cohort playtest explicitly includes slow readers and half-open connections.

## Decision

Producers (room ticker, dispatch handlers) only enqueue onto a bounded per-client send queue.
When the queue is full, the oldest STATE frame is dropped (newest state wins); responses to requests are never dropped.
Only the client's writer thread performs socket writes.

## Consequences

- A slow client sees choppy rendering; the room and all other players are unaffected.
- Requires queue_lock + condvar per client, last in the lock order (ADR 0004).
- Persistent dead peers are detected by EPIPE on write (SIGPIPE ignored, ADR 0008), not by timeouts in the ticker.

## Q&A this answers

"Show me where you handle a slow client. What happens to the room if one client stops reading?"
