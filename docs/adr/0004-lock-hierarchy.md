# ADR 0004: Lock hierarchy

## Status

Accepted (2026-07-08)

## Context

The handout requires the README to document which mutex protects which structure and a global acquisition order, with code conforming to it.

## Decision

Three tiers, always acquired in this order and never in reverse:

```
rooms_table_lock  ->  room->mutex  ->  client->queue_lock
```

- `rooms_table_lock`: the global room directory (create/lookup/destroy rooms).
- `room->mutex`: everything inside one room (players, boards, tick state).
- `client->queue_lock`: one client's bounded send queue.

The log ring's internal lock is standalone: held only for a non-blocking push/drain, never together with the tiers above in a way that nests another lock inside it.

Rules: never hold any mutex across a blocking syscall; no thread ever holds two room mutexes (cross-room effects go through the garbage pipe, ADR 0005).

## Consequences

- Broadcast path (ticker holds room->mutex, then takes each queue_lock briefly) is legal and enqueue-only, so no blocking call is made under either lock.
- Room lookup takes rooms_table_lock, then room->mutex, then releases the table lock - short critical section on the hottest global lock.

## Q&A this answers

"What is your global lock acquisition order? Show me one site that respects it and one that could deadlock if you got the order wrong."
