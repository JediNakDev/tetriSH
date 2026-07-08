# ADR 0010: Route-table dispatcher

## Status

Accepted (2026-07-08)

## Context

The live extension pool repeatedly asks for "add a new HTTTP method" under a 20-minute clock, and the handout calls dispatcher extensibility a strategic choice.

## Decision

Dispatch is a static array of `{method, path_pattern, handler_fn}` entries.
Patterns like `/room/{id}/player/{pid}` bind path parameters passed to the handler.
Lookup: match method + pattern; method exists but path doesn't -> 404; nothing matches -> 400/404 per HTTTP rules.

## Consequences

- Adding PAUSE = one table row + one handler function; the diff walk in the live extension is two hunks.
- Cross-cutting requirements (Player-Id check, logging every request, Date header on responses) live in the dispatch loop once, not per handler.

## Q&A this answers

"Add a new HTTTP method including parser handling, dispatch, a reachable 409, and a log entry" - the log entry and dispatch are table-driven; only the 409-producing handler is new logic.
