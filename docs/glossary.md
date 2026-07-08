# tetriSH glossary

- **Room**: a game session containing one or more players; owns a mutex, per-player board state (via libtetrisbrain), and a ticker thread.
- **Ticker**: the per-room thread that advances gravity at `tick_hz` and enqueues STATE broadcasts.
- **Send queue**: a bounded, per-client queue of outbound frames; the client's writer thread drains it. Full queue drops the oldest STATE frame.
- **Garbage event**: a fixed-size record written to the garbage pipe when a room clears >= 2 lines in one move; consumed by the garbage-router thread and injected into a target room.
- **Log record**: one structured log line (timestamp, level, message) produced by any tetrisd thread via `log()` and shipped to tetrislogd.
- **Control plane**: the local-only Unix socket channel between tetrisctl and tetrisd, independent of the public TCP listener.
- **Session**: the authenticated, encrypted channel established by libtetrissh between a client and tetrisd before any HTTTP traffic.
- **Frame**: `[4-byte big-endian length][AES ciphertext]` on the wire; carries exactly one HTTTP message (<= 64 KiB).
- **Dispatch route**: a `{method, path_pattern, handler_fn}` entry in tetrisd's route table.
- **Drop counter**: an observable count of records dropped by a producer when its downstream (log ring, logger IPC, garbage pipe, send queue) is full.
