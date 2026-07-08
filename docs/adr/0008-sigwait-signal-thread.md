# ADR 0008: Signals via sigwait in a dedicated thread

## Status

Accepted (2026-07-08)

## Context

tetrisd must handle SIGTERM (graceful shutdown), SIGHUP (reload), SIGUSR1 (state dump) and ignore SIGPIPE.
Async handlers in a multithreaded process are restricted to async-signal-safe functions and can run on any thread.

## Decision

`main()` blocks SIGTERM/SIGHUP/SIGUSR1 with `pthread_sigmask` and ignores SIGPIPE before creating any thread, so all threads inherit the mask.
One dedicated signal thread loops on `sigwait` and handles each signal with ordinary code: set the shutdown flag and wake sleepers (TERM), re-read the runtime-applicable `.tetrishrc` subset (HUP), dump state through logship (USR1).

## Consequences

- No async-signal-safety constraints: the signal thread can lock mutexes, allocate, and log like any other thread.
- Exactly one shutdown initiation path, shared with `tetrisctl shutdown` (ADR 0007).
- Broken pipes surface as EPIPE from write() in the client writer thread, which tears down that client only.

## Q&A this answers

"I kill -SIGTERM your tetrisd while a game is in progress. Walk me through the shutdown path. Where does each thread learn it should exit?"
