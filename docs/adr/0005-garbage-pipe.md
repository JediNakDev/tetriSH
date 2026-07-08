# ADR 0005: Battle royale garbage via pipe() + router thread

## Status

Accepted (2026-07-08)

## Context

Garbage transfer between rooms must use a real IPC mechanism; a direct function call into another room's state does not count.
POSIX message queues (`mq_open`) are unimplemented on macOS, where we develop; shared memory rings are the hardest option to debug.

## Decision

One `pipe()` pair created at startup plus a single garbage-router thread.
A room ticker that clears >= 2 lines writes one fixed-size `garbage_event` struct to the pipe; the struct is <= PIPE_BUF, so the write is atomic and needs no sender-side lock.
The router thread blocks on `read()`, picks a target room in a different room, and injects garbage rows under `rooms_table_lock -> room->mutex`.

## Consequences

- Kernel IPC on both macOS and Linux with zero platform divergence.
- Decouples source and target rooms: no thread ever holds two room mutexes, keeping ADR 0004 simple.
- The pipe is a bounded kernel buffer: if the router falls behind, ticker writes would block, so the ticker writes with O_NONBLOCK and drops + logs the event on EAGAIN.
- Retargeting policy (e.g. live-extension "highest score room") is one function in the router.

## Q&A this answers

"A garbage row arrives from another room while the local ticker is mid-tick. What synchronises this?" - the router takes that room's mutex, same as the ticker; the pipe serialises cross-room flow.
