# ADR 0011: tetrislogd launched by tetrish, not by tetrisd

## Status

Accepted (2026-07-08)

## Context

The handout leaves the startup sequence open: tetrish launches both daemons, or tetrisd spawns tetrislogd itself.
tetrislogd must survive a tetrisd restart, and fork() from a multithreaded tetrisd is constrained (child must execve immediately).

## Decision

tetrish launches tetrislogd and tetrisd as two independent background daemons (PA1 `dspawn` path); tetrislogd first, then tetrisd.
A convenience builtin (e.g. `tetris-up`) may launch both in order, but they remain unrelated processes.

## Consequences

- Genuinely separate failure domains: neither daemon is the other's parent, so either can die and restart without reparenting concerns.
- tetrisd never forks, avoiding fork-from-threads hazards entirely.
- Startup order matters only softly: if tetrisd starts first, log sends drop-and-count until tetrislogd is up (ADR 0006), and the drop counter makes the gap observable.

## Q&A this answers

"Who starts tetrislogd, and what happens if it isn't running when tetrisd starts?"
