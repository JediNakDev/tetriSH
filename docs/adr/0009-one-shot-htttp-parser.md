# ADR 0009: One-shot HTTTP parsing (frame = message)

## Status

Accepted (2026-07-08)

## Context

libhtttp may be one-shot (whole buffer in, parsed message out) or streaming (feed bytes incrementally).
The secure session layer already frames the stream: every libtetrissh frame carries exactly one complete HTTTP message (64 KiB limit, oversize = 413).

## Decision

One-shot parsing.
tetrisd's reader thread receives one decrypted frame from libtetrissh and hands the complete buffer to libhtttp; there is no incremental parser state.

Note: libhtttp itself is a teammate's module and still in flux; this ADR records the contract tetrisd assumes at its boundary.

## Consequences

- No parser state machine across reads - simpler code, simpler unit tests (buffer in, message or error out).
- Depends on the framing invariant; if an HTTTP message ever spans frames, that is a protocol violation rejected at the session layer, not handled by the parser.

## Q&A this answers

"Is your parser one-shot or streaming, and why?" - the framing layer already guarantees message boundaries, so streaming would be complexity with no requirement behind it.
