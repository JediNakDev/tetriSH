# ADR 0006: Logger IPC via Unix datagram socket + in-process ring

## Status

Accepted (2026-07-08)

## Context

tetrislogd is a separate process; game-critical threads must never block on logging; drops must be counted; tetrislogd must survive tetrisd restarts.
POSIX mq is unavailable on macOS; FIFOs have painful lifecycle/reconnection semantics.

## Decision

Two stages:

1. `log()` from any thread does a non-blocking push into an in-process ring buffer; when full it drops and increments a local counter.
2. A dedicated log-shipper thread drains the ring and forwards one record per datagram over a Unix datagram socket (path from `.tetrishrc` `log_ipc`) using non-blocking `sendto`; EAGAIN or ECONNREFUSED = drop + count.

## Consequences

- Datagram = message-oriented: no framing code, one record per send.
- Connectionless: tetrislogd restarting just means a few EAGAIN/refused drops; no reconnect state machine in tetrisd. tetrislogd surviving a tetrisd restart is trivial for the same reason.
- Two observable drop counters: tetrisd-local (ring/send) queryable via tetrisctl, and tetrislogd's own receive-side counter with its periodic summary line.

## Q&A this answers

"Your tetrislogd IPC channel fills up. Show me the line that decides to drop. What is the drop counter, and how does it become visible?" and "Your tetrislogd dies. What does tetrisd do?"
