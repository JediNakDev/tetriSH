# tetriSH

## Need to be reviewed

- Makefile
- tetrish/system_programs/sys
- tetrish/system_programs/dcheck
- tetrish/system_programs/backup

## TODO

### tetrisd implementation roadmap

Build order for the Systems role (tetrisd + its IPC pairs).
The rule behind the ordering: each step must be demonstrable on its own, and no step may block on a teammate's library.
Where a step needs a boundary owned by someone else (libtetrissh, libhtttp, libtetrisbrain), stub that boundary first and swap in the real one when it lands.
Architecture rationale for every decision below lives in [docs/adr/](docs/adr/); vocabulary in [docs/glossary.md](docs/glossary.md).

#### Phase A - things you own end to end (no teammate dependency)

- [ ] **1. Config loader (`.tetrishrc`).**
  Parse `listen_port`, `cert_path`, `key_path`, `ca_path`, `log_path`, `log_ipc`, plus the control-plane socket path.
  Reuse the existing `rc_parser` in `src/tetrish/lib/` rather than writing a new one.
  Test: print the parsed config; assert sensible defaults when a directive is absent.

- [ ] **2. Signal thread + shutdown lifecycle** (ADR 0008).
  Block signals in `main()` before any thread, ignore SIGPIPE, run the `sigwait` loop.
  Wire SIGTERM to a shutdown flag that unwinds the process cleanly.
  Test: `./bin/tetrisd &` then `kill -TERM` and `kill -HUP` - clean exit, no leaks under valgrind.

- [ ] **3. Logger IPC: `logship` + `tetrislogd`** (ADR 0006).
  You own both ends. In-process ring buffer, log-shipper thread, Unix datagram socket, drop counter.
  tetrislogd writes records to `log_path`, survives a tetrisd restart, handles SIGTERM/SIGHUP.
  Test: fire dummy records, confirm they land on disk; flood the ring and watch the drop counter climb.

- [ ] **4. Control plane: `ctl` + `tetrisctl`** (ADR 0007).
  Unix stream socket, line-based `status` / `shutdown`.
  `shutdown` reuses the same flag as SIGTERM.
  Test: `tetrisctl status` and `tetrisctl shutdown` with no networking or crypto in the picture yet.

- [ ] **5. TCP listener + client reader/writer threads, PLAINTEXT** (ADR 0001, 0002, 0003).
  Accept loop, one reader + one writer thread per client, the bounded send queue with drop-oldest.
  Skip crypto and HTTTP for now - echo raw bytes.
  Test: two `nc` clients at once; confirm concurrency and that a stalled reader never blocks the other client.

#### Phase B - integrate teammates' libraries (stub, then swap)

- [ ] **6. Secure session (libtetrissh).**
  Slot `session_handshake` / `session_send` / `session_recv` into the client threads so every frame is encrypted (ADR 0009 framing invariant).
  Until the library lands, stub it as a passthrough so Phase A stays green.
  Test: capture traffic in Wireshark and confirm post-handshake bytes are ciphertext.

- [ ] **7. HTTTP parse + route-table dispatch** (ADR 0010).
  Feed each decrypted frame to libhtttp, route `{method, path}` to a handler, return canned status codes (200/400/404).
  Test: send JOIN / bad-method / bad-path, assert correct status codes.

- [ ] **8. Rooms + ticker + game logic (libtetrisbrain).**
  Rooms table under `rooms_table_lock`, per-room ticker, JOIN/START/MOVE/ROTATE/DROP mutate authoritative state, ticker broadcasts STATE via the send queues.
  **This completes the baseline MVP** - the required vertical slice from `tetrisu` down to `libtetrisbrain` and back.

#### Phase C - after baseline MVP works

- [ ] **9. Battle Royale garbage** (ADR 0005).
  Garbage pipe + router thread; a >=2-line clear injects garbage into a different room.
  The handout is explicit: do this only after the baseline is solid.
