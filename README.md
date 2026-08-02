# tetriSH

A multiplayer terminal Tetris, written in C, over a custom encrypted transport
and a custom HTTP-like protocol — plus the shell and system programs that host
it.

The server owns the rules. Clients forward keystrokes and render what they are
sent; they never simulate the board.

---

## Components

| Binary | Role |
|---|---|
| `bin/tetrisd` | Game server. Accepts TCP, forks and execs one `bin/session` per client, and runs a single admin thread that owns rooms. |
| `bin/session` | One process per connected player. Runs the tetrissh handshake, drives that player's board at 20 Hz, talks to the admin thread over a `socketpair`. |
| `bin/tetrisu` | Player client. ncurses lobby and board renderer. |
| `bin/tetrislogd` | Log collector. Reads `AF_UNIX SOCK_DGRAM` datagrams and appends timestamped lines. |
| `bin/tetrisctl` | Admin client. |
| `./tetrish` | Interactive shell. Built to the repo root, not `bin/`. |
| `bin/{ld,ldr,find,sys,dcheck,dspawn,backup}` | Standalone system programs, run from the shell via `PATH`. |

### Libraries

| Library | Contents | Links against |
|---|---|---|
| `libcommon` | `GameState` (the shared data model), the log wire format, the rc reader | libc |
| `libtetrisbrain` | Rules engine: collision, locking, line clears, scoring, deterministic piece stream. No I/O, no clock. | libcommon |
| `libhtttp` | HTTTP grammar — parse and serialize, both directions | **libc only** |
| `libtetrissh` | Encrypted session: RSA-PSS + X.509 handshake, AES/HMAC framing | OpenSSL |
| `libtui` | ncurses widgets — menus, forms, modals, progress | ncurses |

`libhtttp` and `libtetrissh` have no compile-time or link-time dependency on
each other. They meet only in the application, which pipes plaintext out of
`session_recv` into `htttp_parse_*`.

---

## Building

Requires a C compiler, OpenSSL 3, ncurses, and pthreads. On macOS the Makefile
expects OpenSSL from Homebrew at `/opt/homebrew/opt/openssl@3`.

```sh
make all      # libraries, daemons, clients, shell, system programs
make test     # 46 tests: htttp 22, session 7, logd 7, board 10
make clean
```

Everything builds under `-Wall -Wextra -O2` with no warnings.

`bin/tetrisd` and `bin/session` are deliberately separate targets: `session.c`
has its own `main()`, so a single glob over `src/tetrisd/*.c` would link two
`main` symbols into one binary.

---

## Running

Paths are resolved relative to the working directory, so run from the repo root.

```sh
# server — TETRISD_ROOT locates auth/, and survives a daemonised chdir("/")
TETRISD_ROOT=$PWD ./bin/tetrisd

# client
./bin/tetrisu [server-ip] [port]     # default 127.0.0.1:5555
./bin/tetrisu --mock [scenario]      # no server needed
```

Mock scenarios — `normal`, `slow`, `notowner`, `drop` — drive the UI against a
fake backend that runs the real rules engine on a real timer, so the client can
be exercised with no server present.

### Keys

| Screen | Keys |
|---|---|
| Lobby | `↑`/`↓` move, `Enter` select, `q` quit |
| Room | `S` start (owner only), `Q` leave |
| Game | `a`/`←` `d`/`→` move · `z` rotate CCW · `↑` rotate CW · `s`/`↓` soft drop · `Space` hard drop · `c` hold · `q` leave |

### Shell

```sh
./tetrish
```

Reads `.tetrishrc` from its own directory: a `PATH=` line is exported, every
other non-empty line is run as a command at startup. Builtins are `cd`, `help`,
`exit`, `usage`, `env`, `setenv`, `unsetenv`; anything else is `fork` +
`execvp`, found through `PATH`.

### Logging

`bin/tetrislogd` binds the socket and appends to the log file. Flags: `-s`
socket path, `-f` log file (`-` for stdout), `-l` minimum level, `-e` mirror to
stderr, `-h` help. `SIGHUP` rotates.

Senders never block: `log_send` is a non-blocking `sendto`, and a wedged
collector costs dropped records — counted by `log_dropped()` — not a stalled
game loop.

---

## Configuration

`.tetrishrc` in the working directory, modelled on `sample.tetrishrc`:

```
PATH=PATH_TO_THIS_PROGRAM/bin:/usr/bin:/bin

log_path  = var/log/tetrisd.log
log_ipc   = var/run/tetrislogd.sock
log_level = debug
log_send_attempts = 2

clear
```

Three independent readers share this one file and ignore keys they do not own:
the shell's line classifier, `tetrislogd`'s config loader, and `libcommon`'s log
settings. Precedence is built-in defaults, then `.tetrishrc`, then CLI flags.

The listening port (5555) and the CA path are compile-time constants, not rc
keys.

### Certificates

`auth/` holds `cacsertificate.crt`, `server_signed.crt` and `private_key.pem`.
Regenerate with `auth/generate_keys.sh`. The server signs a client nonce with
its private key; the client verifies the returned certificate against the CA
before wrapping a session key for it.

---

## Protocol

Two layers. `libtetrissh` provides an encrypted, length-prefixed session;
`libhtttp` provides the message grammar carried inside it.

**Client → server.** Every command is an htttp *request*. The server dispatches
on the method alone and ignores the path, so the client sends `/` for all of
them.

| Method | Body |
|---|---|
| `JOIN` | one raw byte — room id, `0` creates a new room |
| `LEAVE` | — |
| `START` | — (room owner only) |
| `MOVE` | one raw byte — `0` left, `1` right |
| `ROTATE` | one raw byte — `0` CCW, `1` CW |
| `DROP` | one raw byte — `0` soft, `1` hard |
| `HOLD` | — |

Arguments are **raw byte values, not ASCII**: the server reads them with
`body_byte()`, so sending `"1"` would decode as 49.

**Server → client.** State updates are pushed as *requests*, because they are
unsolicited. Refusals come back as *responses*, because they answer a command
the client just sent.

| Frame | Shape | Body |
|---|---|---|
| `UPD_GAME` | request | `GameState`, 1116 bytes, every 50 ms while playing |
| `UPD_SESSION` | request | `SessionState`, 16 bytes, on every lobby change |
| `UPD_RESULT` | request | `int32` winning player id |
| refusal | response | `403` not the owner · `409` conflict · `429` full |

`UPD_SESSION` is the only acknowledgement `JOIN`, `LEAVE` and `START` receive.
Accepted gameplay commands get no reply at all.

Both ends parse and both ends serialize, which is why `libhtttp` is symmetric
and knows nothing about the game.

### Handshake

The client sends a 32-byte nonce; the server returns an RSA-PSS signature over
it plus its X.509 certificate; the client verifies the certificate against the
CA, checks the signature, then wraps a fresh 32-byte session key with RSA-OAEP.
That key is `HMAC-SHA256 key (16) || AES-128 key (16)`.

Handshake messages use an 8-byte length prefix, private to the library. Traffic
frames use a 4-byte big-endian prefix. Because a frame is delivered whole,
`htttp_parse_*` never needs a buffered state machine.

---

## Layout

```
include/            public headers, one directory per library
  libcommon/          gamestate.h, logmsg.h, rc.h
  libtetrisbrain/     tetrisbrain.h, action.h, board.h, piece.h, rng.h
  libhtttp/           htttp.h
  libtetrissh/        tetrissh.h
  libtui/             tui.h
  tetrisd/            tetrisd.h, adminmsg.h, room.h, session.h
  tetrisu/            client.h, screens.h, game_screen.h, render.h, mock.h
src/                implementations, mirroring include/
  libtetrissh/        common.h lives HERE, not include/ — the OpenSSL
                      surface stays private to the library
tests/              test_htttp, test_session, test_logd, test_board,
                    test_client, and the renderer harnesses
auth/               CA, server certificate, private key
var/log, var/run    log file and log socket
bin/                every binary except ./tetrish
```

`gamestate.h` lives in `libcommon`, not `libtetrisbrain`, because the server
serializes the state and the client renders it — all three must agree on the
layout, and none should have to inherit the rules engine.

---

## Testing

```sh
make test
```

Runs four suites with no network and no server: `libhtttp` grammar including
injection and boundary cases, the tetrissh handshake and framing, the logging
pipeline end to end, and the rules engine.

Two harnesses sit outside `make test` because they need a live server or a
terminal: `bin/test_client` (protocol integration, needs a running
`bin/tetrisd` and real certificates) and `make gui`, which builds the renderer
harnesses — hand-built board fixtures, a scripted playthrough, and a
manual-gravity keyboard harness.
