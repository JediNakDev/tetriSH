# ADR 0007: Control plane on a Unix stream socket, line-based protocol

## Status

Accepted (2026-07-08)

## Context

tetrisctl must reach tetrisd over local-only real IPC (not the public TCP port), and the control plane must stay available while the TCP listener is saturated.

## Decision

A dedicated ctl-listener thread accepts connections on a Unix stream socket under `var/run/` (path from `.tetrishrc`).
Wire format: simple line-based commands ("status", "shutdown"), one response block per command.

## Consequences

- Completely separate fd, thread, and backlog from the public listener - flooding TCP cannot starve `tetrisctl shutdown`.
- `shutdown` sets the same orderly-shutdown flag as SIGTERM, so there is one shutdown path to test.
- Open point: the handout also says the ctl wire format "follows HTTTP, and it is fixed". We start line-based while libhtttp is in flux; if HTTTP is confirmed as mandatory here, only the ctl parse/serialise layer changes - the socket, thread, and command set stay.

## Q&A this answers

"I run tetrisctl shutdown while the public TCP listener is being flooded. Why does the control command still work?"
