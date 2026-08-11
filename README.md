# tetriSH

A multiplayer terminal Tetris, written in C, over a custom encrypted transport
and a custom HTTP-like protocol — plus the shell and system programs that host
it.

The server owns the rules. Clients forward keystrokes and render what they are
sent; they never simulate the board.

---

## Components

| Binary                                               | Role                                                                                                                                               |
| ---------------------------------------------------- | -------------------------------------------------------------------------------------------------------------------------------------------------- |
| `bin/tetrisd`                                        | Game server. Accepts TCP, forks and execs one `bin/session` per client, and runs a single admin thread that owns rooms.                            |
| `bin/session`                                        | One process per connected player. Runs the tetrissh handshake, drives that player's board at 20 Hz, talks to the admin thread over a `socketpair`. |
| `bin/tetrisu`                                        | Player client. ncurses lobby and board renderer.                                                                                                   |
| `bin/tetrislogd`                                     | Log collector. Reads `AF_UNIX SOCK_DGRAM` datagrams and appends timestamped lines.                                                                 |
| `bin/tetrisctl`                                      | Admin client. Speaks HTTTP over a local AF_UNIX control socket: status, shutdown, rooms, players, kick.                                            |
| `./tetrish`                                          | Interactive shell. Built to the repo root, not `bin/`.                                                                                             |
| `bin/{ld,ldr,find,sys,dcheck,dspawn,dspawn2,backup}` | Standalone system programs, run from the shell via `PATH`. `dspawn2` is `dspawn` for daemons that need the project root or a pidfile.              |

### Libraries

| Library          | Contents                                                                                              | Links against |
| ---------------- | ----------------------------------------------------------------------------------------------------- | ------------- |
| `libtetrisutil`      | `GameState` (the shared data model), the log wire format, the rc reader                               | libc          |
| `libtetrisbrain` | Rules engine: collision, locking, line clears, scoring, deterministic piece stream. No I/O, no clock. | libtetrisutil     |
| `libhtttp`       | HTTTP grammar — parse and serialize, both directions                                                  | **libc only** |
| `libtetrissh`    | Encrypted session: RSA-PSS + X.509 handshake, AES/HMAC framing                                        | OpenSSL       |
| `libtetrisui`    | ncurses widgets — menus, forms, modals, progress                                                      | ncurses       |
| `libtetrisdb`    | SimpleDB access: a `PipeRunner` child, a bounded queue, one worker thread                             | pthreads      |

`libhtttp` and `libtetrissh` have no compile-time or link-time dependency on
each other. They meet only in the application, which pipes plaintext out of
`session_recv` into `htttp_parse_*`.

---


## Server architecture

`tetrisd` uses one listener thread, one room/admin thread, and one local control-plane thread.
The listener accepts TCP connections, creates an `AF_UNIX SOCK_STREAM` socketpair, then forks and immediately execs one `bin/session` process per player.
Each session process performs the secure handshake, parses HTTTP, advances one authoritative board at 20 Hz, and sends fixed-size room events to the admin thread.
The admin thread is the sole owner of the client and room tables, so room membership, starts, scores, results, and broadcasts need no mutex.
The control thread accepts local admin connections and hands validated requests to that same owner over a pipe.

This is the process-per-session reference design with a single-owner room coordinator.
Compared with a single event-loop process, it spends more memory and process slots, but a failed handshake or malformed client can only terminate its own session process.
Compared with thread-per-session, it avoids sharing OpenSSL, parser, and per-board state between clients, and `exec` removes the unsafe post-`fork` copy of the multithreaded parent before any session work begins.
Compared with a process-per-room design, it keeps room membership and cross-player broadcasts in one coordinator, so ownership changes and result calculation are serial and deterministic rather than a distributed-state problem.
The tradeoff is that every state broadcast crosses both the admin socketpair and the encrypted TCP connection, and the daemon must reap one child per connected player.

Signals follow the same ownership rule.
`SIGTERM` and `SIGINT` wake the normal shutdown path, `SIGHUP` asks the admin thread to reload `.tetrishrc` and replace the TCP listener only after the new port binds successfully, and `SIGUSR1` asks the admin thread to write a consistent room/player snapshot to `tetrislogd`.
The signal handlers themselves only write one byte to a non-blocking pipe.

When an encrypted push reaches a closed connection, `write()` reports `EPIPE` as `SESSION_ERR_IO`.
The session loop immediately closes both its client and admin descriptors and exits, after which the admin thread observes EOF, removes the player from the room, broadcasts the new roster, and reaps the child.

### Concurrency and locking

Concurrency is controlled primarily by ownership, not by shared-data mutexes.
The listener thread alone owns the TCP listening descriptor and performs `accept`, `socketpair`, `fork`, and listener replacement.
The admin thread alone owns `g_fds`, `g_pids`, the client table, the room table, and all room routing.
The control thread owns the local control listener and passes parsed requests to the admin thread through `g_ctl_notify`.
Each executed `session` process owns one client socket, one admin socket, one secure-session object, and one `GameState`.
Communication across these boundaries uses pipes or socketpairs, so the room and game structures are never concurrently mutated.

`g_stop_lock` is the only mutex in `src/tetrisd` and protects only `g_stop_requested`.
The linked logger has its own internal `glb_sender_lock`, acquired with `pthread_mutex_trylock` so a contended sender drops and counts the record instead of waiting.
The complete global acquisition rule is that neither mutex may be nested: `g_stop_lock` is followed by nothing, and `glb_sender_lock` is followed only by non-blocking logger socket operations.
No code may log or perform file-descriptor I/O while holding `g_stop_lock`.
`request_stop()` is the reference site: it changes the flag, releases `g_stop_lock`, and only then calls `log_send()` and writes the quit pipe.
Because there is no second mutex in `src/tetrisd`, reverse daemon-mutex ordering is structurally impossible rather than merely forbidden by convention.

The corresponding lifecycle order is listener/control stop, join both accepting threads, signal admin shutdown, then join the admin thread.
The normal shutdown path in `main()` respects that order.
Reversing it by stopping or joining the admin thread before the listener would allow the listener to fork and publish a session after the only consumer had exited, leaving an orphaned child and an undrained descriptor.

No mutex is held across `accept`, `poll`, `read`, `write`, secure-session I/O, logging, `waitpid`, or a thread join.
The admin-side session socketpairs are non-blocking, and a session that cannot drain a complete admin message is disconnected so it cannot stall other rooms.
After the multithreaded daemon calls `fork()`, the child uses only async-signal-safe `close`, `exec`, `write`, and `_exit` calls.
File-descriptor argument strings are prepared before `fork()`, and all parsing, logging, allocation, and session work begins only after `exec` installs a fresh process image.

`tests/test_load.c` is the end-to-end load check.
It exercises the full 254-session capacity as one room, as 254 one-player rooms, and as 20 rooms containing a fixed uneven distribution of players.
Every independently encrypted and guest-authenticated client sends moves at 10 commands per second, and every client must receive game-state broadcasts before a graceful daemon shutdown.
The timing and single-room identifier can be overridden at runtime, for example: `SETTLE_MS=8000 LOAD_MS=10000 COMMAND_INTERVAL_MS=100 ONE_ROOM_ID=42 ./bin/tests/test_load`.
Unset values retain their defaults, and invalid or out-of-range values fail before a daemon starts.
Connection and daemon diagnostics are hidden by default; set `TETRISH_TEST_VERBOSE=1` to show them.

### Game rules

`libtetrisbrain` is a pure deterministic state engine.
It only mutates the caller-owned `GameState` and performs no logging, file, network, terminal, clock, or random-device I/O.
The same seed and inputs therefore produce the same game.

Pieces use four fixed North/East/South/West rotation grids.
A blocked rotation tries horizontal kicks right, then left, from one cell through the piece box width.
This is the project's simple kick system, not guideline SRS.

Line clears score 100, 300, 500, or 800 points for one through four rows.
The level and gravity rate are currently constant.
The server calls the engine at 20 Hz, and gravity moves the piece once every 20 ticks, or once per second.

A grounded piece locks after 10 ticks, or 500 ms.
A successful move or rotation resets that delay, soft drop does not bypass it, and hard drop locks immediately.
Locking clears rows, updates score, re-enables hold, and spawns the next deterministic piece.

### Client rendering and keys

`tetrisu` renders each server-pushed `GameState` with ncurses and never applies a move locally.
Each frame erases and redraws two-column colored cells, dims the six-row spawn buffer, shows a pale landing ghost, frames the 10 by 20 playfield, and draws score, lines, level, hold, next pieces, identity, and room standings beside it.
Keyboard input and network frames share one `poll()` loop, so neither blocks the other.

| Screen | Keys |
| ------ | ---- |
| Game | `a` or Left: move left; `d` or Right: move right; `z`: rotate counter-clockwise; Up: rotate clockwise; `s` or Down: soft drop; Space: hard drop; `c`: hold; `q`: leave room |
| Waiting room | `s`: start if owner; `q` or Escape: leave room |
| Menus | Up/Down: select; Enter: confirm; `q` or Escape: back |
| Forms | Tab/Down: next field; Up: previous field; Backspace: delete; Enter: submit; Escape: cancel |

`q` exits through normal ncurses cleanup.
`SIGINT` sets a signal-safe cancellation flag, unwinds the active screen, calls `endwin()`, and exits with status 130.
`tests/test_tetrisu_terminal.c` verifies canonical input and echo are restored for both paths using a pseudo-terminal.

---


## Installation

**macOS and Linux only.**
The code is POSIX throughout - `fork`, `execvp`, `setsid`, `AF_UNIX` sockets, `pthreads` - and does not build on Windows.
Use WSL2 if you need it there.

### Required packages

| Package          | Needed for                                             |
| ---------------- | ------------------------------------------------------ |
| `clang` or `gcc` | Everything. The Makefile defaults to `cc`.             |
| `make`           | The build itself.                                      |
| OpenSSL 3        | `libtetrissh`: the handshake and the AES/HMAC framing. |
| ncurses          | `bin/tetrisu` and `libtetrisui`: board and lobby UI.   |
| `java`           | Database                                               |

macOS:

```sh
xcode-select --install
brew install openssl@3 ncurses openjdk
```

Debian or Ubuntu:

```sh
sudo apt install clang make libssl-dev libncurses-dev default-jre
```

### Clone and build

```sh
git clone https://github.com/JediNakDev/tetriSH.git
cd tetriSH
make all
```

### Configure

`.tetrishrc` is not tracked by git, because its `PATH` line has to name your own checkout.
`make all` installs one for you, resolving `PATH_TO_THIS_PROGRAM` in the sample to the absolute path of this repo:

```sh
make rc
```

It never overwrites an existing `.tetrishrc`.
The local file is meant to diverge from the sample - that is the point of it being gitignored - so edit it freely and delete it if you want a fresh copy.

Spacing around the `=` is free, here and on every other directive: both the shell's classifier and `libtetrisutil`'s `rc_get` trim it.

Directives belong to whichever daemon reads them, and the shell passes over them without running them.
Each reader asks `rc_get()`, `rc_get_int()` or `rc_get_bool()` (`libtetrisutil/rc.h`) for the keys it owns, by name, and never sees another line of the file - not another reader's directives, not the shell's `PATH`, not a bare command.
Each takes the caller's fallback, so "default unless the file says otherwise" is one call rather than a call and a branch.
The file is read once per process and answered from that snapshot, so a process cannot end up half-configured from before an edit and half from after; `rc_reload()` takes a fresh one.

The cost of that simplicity is worth stating plainly: **a misspelled key is silently ignored.**
`listen_prot = 5555` reaches no reader, so no reader can complain about it, and the daemon starts on the default port.
Check a key's spelling against `sample.tetrishrc`, which lists every directive tetriSH reads, when something is not taking effect.

---

## Building

Requires a C compiler, OpenSSL 3, ncurses, and pthreads. On macOS the Makefile
expects OpenSSL from Homebrew at `/opt/homebrew/opt/openssl@3`.

```sh
make all      # libraries, daemons, clients, shell, system programs
make client   # tetrish and tetrisu, with client-side libraries only
make test     # 54 tests: htttp 22, board 10, session 7, logd 7, db 8
make clean
```

Everything builds under `-Wall -Wextra -O2` with no warnings.

`bin/tetrisd` and `bin/session` are deliberately separate targets: `session.c`
has its own `main()`, so a single glob over `src/tetrisd/*.c` would link two
`main` symbols into one binary.

---

## Running

**Everything runs inside `./tetrish`.**
The shell is the entry point: it exports `PATH` from `.tetrishrc`, so every
binary is reached by bare name, exactly as `dcheck` or `sys` are. Launching a
daemon straight from your own shell bypasses the `PATH` and rc handling that
`tetrish` exists to provide.

Start the shell from the repo root. Paths throughout the tree are relative to
the working directory, and the shell reads `.tetrishrc` from the directory it
was started in.

```sh
./tetrish
```

That leading `./` is the only one you need: the shell is built to the repo root
rather than `bin/`, so its own directory is not on `PATH`. Everything after it
is a bare name.

At the `$$` prompt:

```
tetrislogd &                       # log collector
tetrisd &                          # game server, port 5555
tetrisu                            # player client
```

Or, for the backgrounded form the assignment asks for:

```
dspawn2 tetrislogd
dspawn2 tetrisd
tetrisu
```

`dspawn2` daemonises without leaving the project root and writes
`var/run/<name>.pid`, so stop either daemon with
`kill $(cat var/run/tetrisd.pid)`.
Use `dspawn2`, not `dspawn`, for both: see [Dspawn2](#dspawn2) below for why
`dspawn` leaves no process running.

Both daemons resolve by bare name under `dspawn2`, since `execvp` inherits the
`PATH` the shell exported.

### Client arguments

```
tetrisu [server-ip] [port]         # default 127.0.0.1:listen_port
```

The client always talks to a real server. `bin/tests/test_client` drives the same
`client_*` API headlessly against a running `tetrisd`, which is how the push
path is exercised without a terminal.

Session workers locate `auth/` through `TETRISH_ROOT`, falling back to the
working directory when it is unset. Under `dspawn2` the working directory is
already the project root, so it needs no setting. It exists for the
`chdir("/")` case, and can be set from the shell with
`setenv TETRISH_ROOT=/absolute/path/to/tetriSH`.

### Keys

| Screen | Keys                                                                                                                 |
| ------ | -------------------------------------------------------------------------------------------------------------------- |
| Lobby  | `↑`/`↓` move, `Enter` select, `q` quit                                                                               |
| Room   | `S` start (owner only), `Q` leave                                                                                    |
| Game   | `a`/`←` `d`/`→` move · `z` rotate CCW · `↑` rotate CW · `s`/`↓` soft drop · `Space` hard drop · `c` hold · `q` leave |

### Shell

Reads `.tetrishrc` from its own directory: a `PATH=` line is exported, every
other non-empty line is run as a command at startup. Builtins are `cd`, `help`,
`exit`, `usage`, `env`, `setenv`, `unsetenv`; anything else is `fork` +
`execvp`, found through `PATH`.

### Logging

`tetrislogd` binds the socket and appends to the log file. It takes no flags:
every setting is a `log_` directive in `.tetrishrc` (`log_ipc`, `log_path` -
`-` for stdout, `log_level`, `log_summary_secs`, `log_db*`), so the running
daemon's configuration is the file you can read rather than a command line you
have to remember. `SIGHUP` rotates.

Senders never block: `log_send` is a non-blocking `sendto`, and a wedged
collector costs dropped records — counted by `log_dropped()` — not a stalled
game loop. Those drops ride the next delivered record to the daemon, which
reports them on a timer:

```
[2026-08-08 00:20:49] [WARN ] pid=32950: dropped 19077 records in last 30s
```

A window that lost nothing prints nothing.

**Who reports:** `tetrisd`, `bin/session`, `tetrisctl` and `tetrisdb` open a
sender at the top of `main` — the first three through `log_open_configured()`
(`include/tetrisd/logpath.h`), which resolves `log_ipc` against `TETRISH_ROOT`
the same way `ctl_socket_path()` resolves `ctl_ipc`. `tetrisu` does **not**
log, deliberately: it is the untrusted end, its records would be a player's
claims about a player's machine, and everything a client causes is already
logged server-side where it can be believed.

`bin/session` opens its own even though `tetrisd` already has one, and must:
it is `fork`+`exec`ed, so `tetrisd`'s socket is closed by `FD_CLOEXEC` and the
fresh image starts with empty sender state either way. A plain `fork` child
would inherit one; an `exec`ed one never does.

Full design in [Logger](#logger) below; to report from a new process, see
[INTEGRATION.md](INTEGRATION.md).

---

## Control plane

`tetrisctl` is the admin CLI. It talks to a running `tetrisd` over an AF_UNIX
socket, never over the public TCP port — so an admin command still gets through
when the game port is saturated. The two share no socket, no thread and no
queue.

```
tetrisctl status                   uptime, session and room counts
tetrisctl shutdown                 stop the daemon gracefully
tetrisctl rooms                    one line per active room
tetrisctl players                  one line per connected session
tetrisctl kick <room> <player>     disconnect one player
tetrisctl reload                   accepted, not yet implemented (501)

--json          print the response body verbatim
--socket PATH   override the resolved socket path
```

Exit codes: `0` success, `1` the daemon refused (4xx/5xx), `2` usage error,
`3` could not connect.

```
$ tetrisctl status
uptime 4m12s  sessions 3  rooms 1

$ tetrisctl players
ROOM   PLAYER  PID      OWNER  SCORE    NAME
1      0       48213    yes    1200     Player 1
1      1       48219    no     800      Player 2

$ tetrisctl kick 1 1
kicked room 1 player 1
```

### Wire format

Plaintext HTTTP inside a 4-byte big-endian length prefix — the same framing
discipline as `libtetrissh` traffic frames, minus the encryption. The channel is
local-only by requirement, so there is nothing to encrypt against, and a
handshake would only add a failure mode to the one command that has to work
when everything else is broken.

| Method        | Path                      | Success                                            | Errors                       |
| ------------- | ------------------------- | -------------------------------------------------- | ---------------------------- |
| `STATUS`      | `/`                       | `200` `{uptime,sessions,rooms}`                    | `500`                        |
| `SHUTDOWN`    | `/`                       | `200`, then graceful teardown                      | —                            |
| `ROOMS`       | `/`                       | `200` `[{id,phase,members,owner}]`                 | `500`                        |
| `PLAYERS`     | `/`                       | `200` `[{room,player,pid,owner,score,lines,name}]` | `500`                        |
| `KICK`        | `/room/<id>/player/<pid>` | `200`                                              | `404` unknown room or player |
| `RELOAD`      | `/`                       | —                                                  | `501` not implemented        |
| anything else | —                         | —                                                  | `400`                        |

`KICK` is room-scoped because `player_id` is only unique within a room — room 1
and room 3 both have a player 0, so a bare player id cannot name a target.
`PLAYERS` prints both fields, so the kick target reads straight off the previous
command.

A kicked player is sent `ADMIN_REJECT` with reason `403` before its socket is
closed, so the client shows a refusal rather than an unexplained disconnect.

### How it is wired

`tetrisd` runs a third thread for the control plane, separate from the TCP
listener. That separation is the whole answer to "the control plane must remain
available even when the public TCP listener is saturated": different socket,
different thread, different backlog, no shared queue.

```
ctl thread    accept -> read frame -> parse HTTTP -> write CtlReq to a pipe
admin thread  read CtlReq -> read the room tables -> serialise -> reply -> close
```

Every byte from outside the process is handled on the ctl thread. The admin
thread — the one routing every game message — receives only a fixed-size,
already-validated struct, so a slow or hostile control client cannot stall room
routing.

The socket is created `0600` with the umask narrowed around the `bind`, because
`bin/dspawn` daemonises with `umask(0)` and would otherwise publish a
world-writable control plane. On startup a leftover socket file is replaced, but
anything that is _not_ a socket is refused rather than deleted.

### Shutdown

`tetrisctl shutdown`, `SIGTERM` and `SIGINT` all land in one teardown path:

```
reply 200 -> wake the accepting threads (self-pipe)
          -> join listener, join ctl thread   (no new sessions can appear)
          -> close each session fd, SIGTERM, bounded waitpid, SIGKILL stragglers
          -> unlink the socket -> exit 0
```

The accepting threads `poll()` a quit pipe alongside their listening socket
rather than blocking in `accept()`, so there is no lost-wakeup window and no
race on a closed fd. Both accepting threads are joined _before_ teardown begins,
so nothing can fork a session while the table is being dismantled.

---

## Configuration

`.tetrishrc` in the working directory, modelled on `sample.tetrishrc`:

```
PATH=PATH_TO_THIS_PROGRAM/bin:/usr/bin:/bin

listen_port = 5555
cert_path   = auth/server_signed.crt
key_path    = auth/private_key.pem
ca_path     = auth/cacsertificate.crt

log_path  = var/log/tetrisd.log
log_ipc   = var/run/tetrislogd.sock
log_level = debug
log_send_attempts = 2
log_summary_secs  = 30

ctl_ipc = var/run/tetrisd.ctl

clear
```

`ctl_ipc` is the control socket, default `var/run/tetrisd.ctl`. A relative value
resolves against `$TETRISH_ROOT`, which `tetrish` exports at startup — that is
what keeps `tetrisd` and `tetrisctl` agreeing on one path even though `bin/dspawn`
`chdir()`s to `/`. An absolute value is used as-is.

Independent readers share this one file and never see keys they do not own:
the shell's line classifier, `tetrislogd`'s config loader, `libtetrisdb`'s
launcher, `libtetrisauth`'s login path, `libtetrisutil`'s log settings, and the
endpoint below. Precedence is built-in defaults, then `.tetrishrc`, then CLI
flags.

### Fallback vs refusal

Every reader treats an absent key, or no `.tetrishrc` at all, the same way:
fall back to the built-in default and start normally. Readers differ on what
happens when a key is *present* with a value they cannot use:

- **`log_*` (tetrislogd, `src/tetrislogd/config.c`) never refuses.** Every
  `log_` directive falls back to its default on any failure - absent,
  missing file, or present-but-unusable (`log_summary_secs = -1`,
  `log_level = verbose`, and so on). `tetrislogd` always starts.
- **`listen_port`, `cert_path`/`key_path`/`ca_path`, the `db_*` keys
  `tetrisdb` consumes (`db_dir`/`db_ipc`/`db_jar`/`db_java`/`db_sessions`),
  and `auth_max_attempts`/`auth_token_ttl`/`auth_pbkdf2_iters` still refuse
  startup** on a present-but-unusable value, so an operator watching
  `tetrisd`/`tetrisdb` start sees the mistake instead of the process quietly
  running on a value nobody chose.
- **`db_timeout`** is validated only where it is consumed -
  `libtetrisauth`'s login path (`auth_conf_load()`) - not by the `tetrisdb`
  launcher, which reads the rest of the `db_` namespace but does not check
  this one on your behalf.

Adding a new `.tetrishrc` key: decide up front which of these two behaviors
it needs, and match the existing readers in that namespace rather than
assuming the other one applies.

### The endpoint

`tetrisd` binds `listen_port`, `bin/session` reads `cert_path` and `key_path` before the handshake, and `tetrisu` reads `ca_path` and the same `listen_port`.
The client reading the server's own directives is deliberate: a checkout is one deployment, and a client that carried its own port would be a second place to change it.

Every path is used as written and is relative to the project root, which is where the shell and both daemons are started from - so no path in the tree is compiled in.
`tetrisu`'s optional `[port]` argument overrides `listen_port`; nothing overrides the key material.

Defaults are the values shown above, so a checkout with no `.tetrishrc` at all still starts and still talks to itself.
A file that exists and carries an unusable value - a port outside 1-65535, an empty path - is refused at startup rather than half-applied.

### Certificates

`auth/` holds `cacsertificate.crt`, `server_signed.crt` and `private_key.pem`.
Regenerate with `auth/generate_keys.sh`. The server signs a client nonce with
its private key; the client verifies the returned certificate against the CA
before wrapping a session key for it.

### What in `auth/` is committed, and what must never be

**Committed on purpose: the TLS material.** `private_key.pem` and the two
certificates are in the repository so a fresh clone can complete a tetrissh
handshake and run `make test` without a setup step. They are development
keys for a coursework project and protect nothing outside it - treat them as
public. Anything resembling a real deployment regenerates them with
`auth/generate_keys.sh` and keeps the result out of git.

**Never committed: `auth/jwt_secret`.** It is the HS256 key `bin/tetrisdb
start` provisions at 32 bytes and `0600`, and it is gitignored. A copy in
history would forge a token for any account.

It _was_ committed briefly, in `5e3808b`, by a `git add -A` that swept it up,
and that commit is on `origin/jedi/auth`. The exposed value is dev material
that guarded nothing real, so it is left in history as a dead value rather
than force-rewriting a pushed branch. Rotating it, if you ever want to, is
`tetrisdb stop`, delete the file, `tetrisdb start` - every old token stops
verifying, which costs nothing because the client discards its token
immediately (#46 decision 5).

Also gitignored and not to be committed: `compile_commands.json`, which is
generated and carries absolute paths from whichever machine produced it, and
`db/lib/*.jar` and `db/dist/`, which are third-party binaries and build output.

---

## Protocol

Two layers. `libtetrissh` provides an encrypted, length-prefixed session;
`libhtttp` provides the message grammar carried inside it.

**Client → server.** Every command is an htttp _request_. Method and path are
both significant: the path carries the room and player the command is about,
and the server checks them against the session rather than trusting them.

| Method   | Path                      | Body            |
| -------- | ------------------------- | --------------- |
| `JOIN`   | `/room/<id>`              | — (`id` 0 creates a new room) |
| `LEAVE`  | `/room/<id>`              | —               |
| `START`  | `/room/<id>`              | — (room owner only) |
| `MOVE`   | `/room/<id>/player/<pid>` | `LEFT` · `RIGHT` |
| `ROTATE` | `/room/<id>/player/<pid>` | `CW` · `CCW`   |
| `DROP`   | `/room/<id>/player/<pid>` | `SOFT` · `HARD` |
| `HOLD`   | `/room/<id>/player/<pid>` | —               |

Bodies are **words, not digits**. An earlier revision sent a raw `0`/`1` byte,
where the byte `0x01` and the character `'1'` were easy to confuse and only one
of them worked; words remove the question.

`HOLD` is ours — the fixed table does not include it, so it rides with the other
per-player actions.

**Headers.** `Content-Length` and `Date` are generated by `libhtttp` itself.
The client adds `Content-Type: application/tetris-command` to any request with
a body, and `Player-Id` to every request except the auth exchange — that one
cannot carry an identity, because it is what establishes one.

**Server → client.** State is pushed as _requests_, because it is unsolicited;
answers to a command come back as _responses_. All three pushes carry
`Content-Type: application/tetris-state`.

| Frame         | Shape    | Body                                            |
| ------------- | -------- | ----------------------------------------------- |
| `STATE`       | request  | `GameState`, every 50 ms while playing          |
| `UPD_SESSION` | request  | `SessionState` — phase, room, owner, roster     |
| `UPD_RESULT`  | request  | `int32` winning player id                       |
| response      | response | a status, no body                               |

> **Deviation, deliberate.** The handout says `STATE` is the only
> server-originated message. We send three. `UPD_SESSION` is load-bearing: it
> is the _only_ acknowledgement `JOIN`, `LEAVE` and `START` ever receive, and
> without it a client cannot tell a successful join from a refused one, nor can
> a non-owner learn the round began. `UPD_RESULT` names the winner, which no
> board snapshot carries. Folding both into `STATE` would mean pushing a full
> board on every lobby change and inventing a "no board yet" encoding for the
> pre-game case. The handout permits added methods provided they are
> documented; this is that documentation.

**Which statuses come back.** Successes are silent — an accepted command is
confirmed by the `STATE` that follows, which is what the client watches, and
answering each one would double traffic on the 20 Hz move path.

| Status | Sent when                                                        |
| ------ | ---------------------------------------------------------------- |
| `201`  | a `JOIN` that **created** the room — the one success we answer     |
| `400`  | body is not one of the words above                               |
| `401`  | no `Player-Id`, or auth not yet passed                           |
| `403`  | path or `Player-Id` claims an identity this session does not hold |
| `404`  | method is real, path is not the shape it requires                |
| `409`  | refused by the room — already in one, or not the owner            |
| `413`  | frame over 64 KiB (see below)                                    |
| `429`  | room or session table full                                       |
| `500`  | our own failure forwarding to the admin thread                   |
| `501`  | no such method                                                   |

One status is deliberately **not** sent: a gameplay command arriving before the
round starts. `START` is answered asynchronously by the admin thread, so a
client that sends input in that window is early rather than wrong — answering
would put a burst of refusals on the wire per player at the busiest moment, and
tell a correct client nothing it can act on.

Both ends parse and both ends serialize, which is why `libhtttp` is symmetric
and knows nothing about the game.

### Design notes

Parsing is **one-shot**: a frame is delivered whole by `libtetrissh`, so
`htttp_parse_*` takes a complete buffer and never needs a buffered state
machine. The parsed message is **zero-copy** — `req->body` points into the
caller's buffer, which must outlive it — and **caller-owned**, so there is no
allocation and nothing to free.

Parse errors map to statuses as: `HTTTP_ERR_MALFORMED` and `HTTTP_ERR_TOOLONG`
→ `400`, `HTTTP_ERR_LENGTH` (body size disagrees with `Content-Length`, in
either direction) → `400`, `HTTTP_ERR_NOSPACE` → `500`, since a buffer too
small to serialize into is ours, not the client's.

### Handshake

The client sends a 32-byte nonce; the server returns an RSA-PSS signature over
it plus its X.509 certificate; the client verifies the certificate against the
CA, checks the signature, then wraps a fresh 32-byte session key with RSA-OAEP.
That key is `HMAC-SHA256 key (16) || AES-128 key (16)`.

The handout describes this as a 32-byte AES-256 key. PA2's `common.c`, which we
are required to use unmodified, splits the 32 bytes into an HMAC key and an
AES-128 key instead. Both cannot be satisfied; using their file as given is the
choice we made, and encrypt-then-MAC buys authenticity that raw AES-256-CBC
would not.

Handshake messages use an 8-byte length prefix, private to the library. Traffic
frames use a 4-byte big-endian prefix.

### Frames, replay, and failure

Each traffic frame is `[4-byte BE length][IV(16) || ciphertext || HMAC(32)]`,
and its plaintext is `[8-byte BE sequence][payload]`.

The sequence number is the **replay defence**. Encryption hides a frame and the
HMAC proves it was not altered, but neither says it is _fresh_: a replayed
frame is bit-for-bit valid and its HMAC verifies. The counter sits inside the
authenticated plaintext, so it cannot be rewritten, and the receiver accepts
only the next number in line — exactly, not merely larger, since TCP already
delivers in order and without duplicates. Counters are per direction and reset
by the handshake.

Failures divide by what survives them:

| Error                 | Session afterwards                                  |
| --------------------- | --------------------------------------------------- |
| `SESSION_ERR_NOSPACE` | usable — that frame is discarded, the stream is fine |
| `SESSION_ERR_TOOBIG`  | receive is dead, **send still works** for one reply  |
| `SESSION_ERR_PROTO`   | dead — replayed frame, or traffic before a handshake |

The `TOOBIG` asymmetry is why `413` is reachable at all. An oversize frame
leaves the _receive_ stream unrecoverable — we read a length we refuse to trust
and never consumed the body, so there is no way to resynchronise — but nothing
is wrong with what we write. The server answers `413`, then closes.

`libtetrissh` never opens or closes the fd. `connect()`, `accept()` and
`close()` are the application's job; `session_close` only zeroes key material.

## Layout

```
include/            public headers, one directory per library
  libtetrisutil/          gamestate.h, logmsg.h, rc.h
  libtetrisbrain/     tetrisbrain.h, action.h, board.h, piece.h, rng.h
  libhtttp/           htttp.h
  libtetrissh/        tetrissh.h
  libtetrisui/        tetrisui.h
  tetrisd/            tetrisd.h, adminmsg.h, room.h, session.h
  tetrisu/            client.h, screens.h, game_screen.h, render.h
src/                implementations, mirroring include/
  libtetrissh/        common.h lives HERE, not include/ — the OpenSSL
                      surface stays private to the library
tests/              test_htttp, test_session, test_logd, test_board,
                    test_db, test_client, and the renderer harnesses
auth/               CA, server certificate, private key
var/log, var/run    log file and log socket
bin/                every binary except ./tetrish
```

`gamestate.h` lives in `libtetrisutil`, not `libtetrisbrain`, because the server
serializes the state and the client renders it — all three must agree on the
layout, and none should have to inherit the rules engine.

---

## Testing

```sh
make test-fast          # ordinary local and pull-request gate
make test-full          # live database, stress, and deterministic render gates
make test-sanitizer     # ASan + UBSan fast profile
make test-fuzz-smoke    # deterministic parser fuzz smoke
make test-endurance     # one-hour load profile
make test-coverage      # diagnostic line and branch reports
```

Test executables are built under `bin/tests/`; `bin/` itself is reserved for production programs.

Runs nine suites with no network and no server: `libhtttp` grammar including
injection and boundary cases, the tetrissh handshake and framing, the logging
pipeline end to end, the rules engine, the control plane's verbs (`test_ctl`
drives `ctl_dispatch` over socketpairs - no fork, no TCP, no handshake), the
`.tetrishrc` surface, the `tetrisdb` CLI, the client's half of the attempt
rule, and `libtetrisauth` and `libtetrisdb`.

### The database tests do not run in CI

Anything needing a live runner - the `tdb_start`/`tdb_submit`/`tdb_stop` path,
`tdb_wire_response` against real markers, every `tdb_socket_exec`, and
`test_auth`'s, `test_history`'s and `test_tetrisdb`'s runner sections -
**skips itself unless `db/dist/simpledb.jar` exists**, and CI cannot build
that jar: `javac` needs `zql.jar` and `jline` on its classpath, and those are
third-party binaries this repository does not carry.

CI runs `make test-fast`, same as locally. `make test-ci` still exists as a
narrower fallback - it drops `test_tetrisdb` whole and sets
`TETRISH_NO_RUNNER=1` so `test_db`, `test_auth` and `test_history` skip their
runner sections without even probing for java - because `test_tetrisdb`'s
cases each fork `bin/tetrisdb` and wait on a real timeout (the
shutdown-timeout case alone spends `STOP_WAIT_MS`, ten seconds), which once
tripped the suite's own 20-second watchdog on a shared macOS runner and
killed the job with `SIGALRM` (commit `628d3bf`). If that reappears on the
current Linux runner, CI goes back to `make test-ci`.

That jar gap is a deliberate trade - no binaries in git - and it means **those
cases are covered on your machine and nowhere else**. Run them before merging
anything that touches `libtetrisdb`, `libtetrisauth` or
`src/tetrisd/history.c`:

```sh
ant -f db/build.xml dist
make test-live-runner
```

The live-runner and full profiles turn a dependency-backed skip into a failure, so a jar that is
present but broken cannot pass quietly. The skips print one line each, so
`make test` output always says which cases did not run.

Two harnesses sit outside `make test` because they need a live server or a
terminal: `test_client` (protocol integration, needs a running `tetrisd` and
real certificates) and `make gui`, which builds the renderer harnesses -
hand-built board fixtures, a scripted playthrough, and a manual-gravity
keyboard harness.

They build into `bin/`, so once `make gui` has run they are on the shell's
`PATH` like everything else:

```
test_gameui              # playable local game, no server, no crypto
test_render_input        # manual gravity: 't' ticks, fixed seed
test_render_fixtures     # renderer against hand-built board states
```

`test_gameui` is the quickest way to play: it links the real rules engine and
the real renderer, with no network and no handshake in the way.

## Dspawn2

`dspawn2` daemonises a tetriSH program without leaving the project root.

### Why not `dspawn`

`dspawn` is the textbook daemoniser and it does the textbook thing: double
fork, `setsid`, `chdir("/")`, close every descriptor.
The `chdir` is where it stops working here.
Every path tetriSH uses is relative to the project root, so a daemon started
from `/` looks for all of them under `/` and finds nothing:

| path                      | resolves to (correct)      | resolves to after `chdir("/")`    |
| ------------------------- | -------------------------- | --------------------------------- |
| `.tetrishrc`              | `<project>/.tetrishrc`     | `/.tetrishrc`, so no config       |
| `var/run/tetrislogd.sock` | `<project>/var/run/...`    | `/var/run/...`, permission denied |
| `var/log/tetrisd.log`     | `<project>/var/log/...`    | `/var/log/...`                    |
| `var/db_log/catalog.txt`  | `<project>/var/db_log/...` | `/var/db_log/...`                 |
| `db/dist/simpledb.jar`    | `<project>/db/dist/...`    | `/db/dist/...`, JVM cannot start  |

The failure is silent, which is what makes it expensive.
`dspawn` points stderr at `/dev/null` and its parent has already exited
successfully, so `dspawn tetrislogd` returns 0, prints nothing, and leaves
no process running.
`session.c` already works around the same `chdir` by routing its paths through
`TETRISH_ROOT`; `dspawn2` removes the need for that workaround rather than
adding another one.

### What `dspawn2` does differently

`dspawn2.c` is `dspawn.c` with four changes, each marked `CHANGE` in the
source so the two files can be read side by side:

| Problem in `dspawn`                               | `dspawn2` instead                                                                          |
| ------------------------------------------------- | ------------------------------------------------------------------------------------------ |
| `chdir("/")` breaks every relative path           | Never chdirs, so the daemon inherits the project root                                      |
| stderr to `/dev/null`, so errors vanish           | fd 1 and 2 are opened on `var/log/<name>.err`                                              |
| No pid anywhere, because the second fork hides it | The daemon writes its own `var/run/<name>.pid` before exec, since `getpid()` survives exec |
| `umask(0)` leaves created files world-writable    | Leaves umask alone: logs and databases are not meant to be world-writable                  |

Everything else is untouched: same double fork, same `setsid`, same fd-closing
loop, same `execvp` at the end of `main`.

The pidfile is not bookkeeping for its own sake.
A daemon that owns a SimpleDB table must be the only process touching it,
because SimpleDB caches pages per process with no cross-process invalidation,
so two copies writing one `.dat` corrupt it silently.
Refusing to start a second instance is the check that prevents that, and it is
why any daemon using `libtetrisdb` should be started through `dspawn2`.

### Usage

The command line is `dspawn`'s, unchanged. From the `tetrish` prompt:

```
dspawn2 tetrislogd
```

```sh
kill $(cat var/run/tetrislogd.pid)         # stop it
```

The pidfile and error log are named after the program, so `tetrislogd`
gets `var/run/tetrislogd.pid` and `var/log/tetrislogd.err`.
A path argument is stripped to its last component, so `bin/tetrislogd` and
bare `tetrislogd` produce the same two filenames.
Plain `kill` sends `SIGTERM`, which is what you want: the clean shutdown path
is what drains pending work and lets a child database flush its pages.
Never `kill -9` a daemon that owns a table.

A second `dspawn2` on a daemon that is already up is refused. A pidfile left
behind by a dead process is treated as stale, not as a conflict, so a restart
after a crash just works.

One limit worth stating: `dspawn2` prevents a second copy of the _same_
daemon, not two _different_ daemons writing the same table. Disjoint table
ownership is a design rule (see `db/docs/c-daemon-integration.md`), and no
program enforces it.

---

## Logger

`tetrislogd` collects every record and writes it to two places: the log
file, and optionally a SimpleDB table. The file is the source of truth. It is
written first and synchronously, so a database that is off, unreachable or
wedged changes nothing about it.

Mirroring is opt-in, via `-d <dbdir>` or `log_db = on` in `.tetrishrc`, because
it needs a JVM and `db/dist/simpledb.jar` while the file sink needs neither.
The table lives in `var/db_log/`, named after its owner: a directory belongs to
exactly one daemon, and a second daemon wanting a database picks its own.

Adding logging or a database to another process is documented separately, in
[INTEGRATION.md](INTEGRATION.md).

### The IPC channel

One AF_UNIX `SOCK_DGRAM` socket, bound by `tetrislogd` at `log_ipc` and
`chmod 0666` so any local tetriSH process can report.
Senders `connect()` to it and `send()`; nobody ever reads from it but the
daemon.

Three properties decided it, and each one removes code that would otherwise
have to exist:

| Property       | What it buys                                                                                                                                              |
| -------------- | --------------------------------------------------------------------------------------------------------------------------------------------------------- |
| Connectionless | A sender never waits for a handshake, and the daemon never tracks peers. A crashed `tetrisd` is not an event the logger can even observe.                 |
| Message-framed | One datagram is one record, indivisibly. A dozen forked session workers cannot tear each other's lines, which is the whole reason logging is centralised. |
| Local-only     | No port, no network exposure. Access control is the filesystem.                                                                                           |

The alternatives, and why not:

- **Stream socket.** Would need `accept()`, a per-peer read loop and reconnect
  logic on both sides, all to re-derive the record boundaries a datagram
  already has.
- **POSIX message queue.** A built-in bounded buffer and an explicit drop
  policy, which is genuinely attractive - but `mq_*` is unimplemented on macOS,
  and the group develops on both.
- **FIFO.** Simplest to open, but it has no reconnection story at all: one
  writer closing can hand the reader a permanent EOF, and there is no way for a
  restarted `tetrisd` to rejoin.
- **Shared-memory ring.** Fastest, and the only option where a wedged reader
  costs the writer nothing at all. Rejected on debuggability: a torn record in
  shared memory is a much worse afternoon than a dropped datagram, and the
  measured bottleneck is `fflush`, not the channel.

### Wire format

The fixed-size C struct in `include/libtetrisutil/logmsg.h`, sent raw. Both ends
compile from that one header, so agreement is a build-time property rather than
a parser.

| Field     | Type          | Bytes | Meaning                                               |
| --------- | ------------- | ----- | ----------------------------------------------------- |
| `pid`     | `pid_t`       | 4     | Sender's `getpid()`                                   |
| `level`   | `log_level_t` | 4     | `0` INFO, `1` WARN, `2` ERROR, `3` DEBUG              |
| `dropped` | `uint32_t`    | 4     | Records this sender lost since its last delivered one |
| `msg`     | `char[256]`   | 256   | NUL-terminated text                                   |

268 bytes, and a datagram of any other length is malformed by definition -
which is the entire validation step. Fields are append-only: order and widths
are the format.

Everything in a record is a **claim**, not a fact, because it crosses a process
boundary from a process the daemon does not authenticate. So the daemon
re-terminates `msg`, replaces control bytes with `.` (an embedded newline would
otherwise let any local process forge whole log lines), prints `pid` as
reported, and refuses a `dropped` claim above 16M as implausible.

### Drop accounting

Senders never block, so a channel that cannot keep up loses records. That is
only an acceptable trade if the loss is **visible**, which is what this is.

```
log_send()            send() returns EAGAIN: the receive queue is full
  |                     g_dropped++      the local count, for log_dropped()
  |                     g_unreported++   the count the daemon has not heard
  v
...                   more records, all dropped the same way
  |
log_send()            a later send() succeeds
  |                     m.dropped = g_unreported       PIGGYBACKED ON THE RECORD
  |                     g_unreported = 0               handed over, no longer ours
  v
serve_one()           st->dropped += m.dropped         before the level filter
  |
summarise()           once per log_summary_secs, from the daemon's own clock
                        "received=8412 filtered=120 malformed=0 truncated=0
                         dropped=47 db_dropped=0 db_errors=0 in last 30s"
```

A dropped record cannot report itself - it never arrived - so the next one that
does carries the count. This costs no extra datagram, no extra channel and no
query interface, and it is exact: the count moves from sender to daemon only
once the carrying datagram is in the kernel's hands.

Three details are load-bearing:

- **The count is collected before the level filter.** A `DEBUG` record thrown
  away by `log_level = warn` still carried an accurate report, and dropping it
  with the record would make a lossy log look healthy.
- **`log_close()` sends a final record if anything is outstanding**, so a
  sender that goes quiet and exits does not take its tail of the count with it.
- **The summary reports every counter, not only drops** - received, filtered,
  malformed, truncated, dropped, db_dropped, db_errors - so throughput is
  visible even in a window that lost nothing. It logs at `WARN` if anything
  in the window was lost or rejected, `INFO` otherwise, and stays silent only
  when every counter is zero: a fully idle window trains no one to skip
  anything, because there is nothing to skip past.

The timer is `SO_RCVTIMEO` on the receive socket: `recvfrom()` returns `EAGAIN`
once a second, and the loop looks at the clock. No thread, no `timerfd` (Linux
only), no `EVFILT_TIMER` (BSD only) - and, importantly, the summary still lands
on time when the channel is dropping _everything_ and no record is arriving to
drive the loop.

`log_summary_secs` in `.tetrishrc` sets the window (default 30, `0` disables);
`-t secs` overrides it. Lifetime totals are in the shutdown banner:

```
tetrislogd stopping: received=8412 filtered=120 malformed=0 truncated=0 \
  dropped=19077 db_dropped=0 db_errors=0
```

### Lifecycle: who starts it, and who may kill it

**Two independent daemons, started from `tetrish`, neither owning the other.**
The operator (or a `.tetrishrc` line, since the shell runs every non-directive
line as a command at startup) launches the logger first:

```
dspawn2 tetrislogd
dspawn2 tetrisd
```

The alternative - `tetrisd` spawning its own logger - was rejected because it
rebuilds the coupling the separate process exists to remove. A logger that is
`tetrisd`'s child dies with a `tetrisd` crash, exactly when its last records
are the ones worth having, and it makes restarting the game daemon mean
restarting logging. `tetrislogd` is deliberately not a double-forking daemon
for the same reason: it stays in the foreground and lets `dspawn2` (or any
supervisor) own it, rather than detaching itself out of reach.

What the ordering buys, given that neither supervises the other:

- **Logger first**, so `tetrisd`'s own startup records have somewhere to go.
  The order is a convenience, not a requirement: a sender that starts first
  drops records until the socket exists and then connects transparently, with
  the drops counted (`tests/test_logd.c`, "sender survives restart").
- **`tetrisd` can be killed and restarted freely.** `tetrislogd` cannot even
  tell: a connectionless socket has no peer to lose. Covered by
  `tests/test_logd.c`, "survives peer restart", which SIGKILLs one sender
  mid-life and checks a second one is served by the same untouched daemon.
- **`tetrislogd` can be restarted under a running `tetrisd`**, which loses only
  the records sent while the socket was gone. Senders reconnect on their next
  call; nothing needs to be told.

Shut down in either order. `tetrisctl shutdown` stops the game daemon;
`SIGTERM` stops the logger after it drains what the kernel already queued.

Table `log`, created on first run:

| column   | type         | holds                                     |
| -------- | ------------ | ----------------------------------------- |
| `id`     | int          | sequence, continued across restarts       |
| `pid`    | int          | sender's pid, as claimed by the sender    |
| `ts`     | int          | epoch seconds (SimpleDB has no date type) |
| `status` | string       | `INFO`, `WARN`, `ERROR`, `DEBUG`          |
| `msg`    | string (128) | record text, truncated                    |

### Flow 1: startup

```
dspawn2 tetrislogd                src/tetrish/system_programs/dspawn2.c
  spawn_daemon()                                fork, setsid, fork; no chdir("/")
    fd 0 -> /dev/null, fd 1,2 -> var/log/tetrislogd.err
    write var/run/tetrislogd.pid                getpid() survives the exec below
  execvp("tetrislogd", ...)                     resolved through the PATH tetrish exported

main()                                          src/tetrislogd/main.c
  tdb_opts_default(&opts.db)                    src/libtetrisdb/schema.c   built-in defaults
  logd_load_rc(RC_PATH, &opts)                  src/tetrislogd/config.c    .tetrishrc overlay
  getopt: -d dbdir / -D jar                                                CLI wins over rc
  install() SIGPIPE/INT/TERM/HUP
  logd_run(&opts, &stats)                       src/tetrislogd/sink.c

logd_run()                                      src/tetrislogd/sink.c
  1. sink_bind(socket_path)                     unlink stale socket, socket, bind, chmod 0666
       SO_RCVTIMEO = 1s                         the summary timer, and the only one
  2. sink_open_log(log_path)                    open O_APPEND
  3. mirror_open(&mirror, opts)                 everything database-related lives here
       tdb_ensure_table(dir, "log", SCHEMA)     src/libtetrisdb/schema.c
         mkdir_p(dir)
         open(log.dat, O_CREAT|O_EXCL)          existing data is never truncated
           write_empty_page()                   4096 zero bytes = one empty page
         catalog_has() / append catalog line     "log (id int, pid int, ...)"
       tdb_start(opts, "select max(id) ...")    src/libtetrisdb/db.c
         tdb_proc_spawn()                       src/libtetrisdb/proc.c
           pipe x2, fork, dup2, execlp java ... simpledb.PipeRunner <catalog>
           read lines until "<<READY>>"
         tdb_proc_exec(probe)                   synchronous, no worker thread exists yet
         pthread_create(worker_main)            from here the worker owns the pipe
       mirror_seed_id(body)                     next_id = max(id) + 1
  4. emit_self("tetrislogd started ...")        first line in the file, first row in the table
  5. while (!g_stop) serve_one(...); summarise(...)
                                                receive loop: ready for records
```

Three orderings in there are load-bearing.
The `.dat` is created before the catalog line, because a catalog naming a
missing `.dat` makes `PipeRunner` fail at startup.
`tdb_ensure_table` runs before `tdb_proc_spawn`, because the catalog is read
once at JVM startup and never reread.
The probe runs before `pthread_create`, because it is only safe while no other
thread can touch the pipe.

### Flow 2: one record, from datagram to row

```
[any process] log_send(LOG_INFO, "...")         src/libtetrisutil/logmsg.c
  m.dropped = g_unreported                      what this sender lost since it last got through
  send() one fixed-size datagram
    failed              -> drop_one(), return   NEVER BLOCKS: this is the drop decision
    sent                -> g_unreported = 0     the count is the daemon's problem now
       |
serve_one()                                     src/tetrislogd/sink.c
  recvfrom()                                    waits up to 1s for one datagram
  timed out (EAGAIN)    -> return 0             the tick that keeps summarise() punctual
  wrong size            -> malformed++, return
  dropped claim > 16M   -> malformed++          implausible; not added to the counter
  else                  -> st->dropped += m.dropped
                                                BEFORE the filter: a discarded record still reports
  no NUL terminator     -> terminate, truncated++
  sanitise()                                    control bytes -> '.', stops log injection
  below min_level       -> filtered++, return
  emit()

emit()                                          src/tetrislogd/sink.c
  now = time(NULL)                              one timestamp serves both sinks
  fprintf(log, ...) + fflush                    FILE FIRST, synchronous, decides the return value
  mirror_write(mirror, m, now)                  then the database
  if opts->echo, repeat on stderr

mirror_write()                                  src/tetrislogd/sink.c
  db == NULL          -> return                 mirroring off, nothing happens
  log_level_str(), trim                         "INFO " -> "INFO"
  truncate msg to 128                           Type.STRING_LEN
  tdb_quote(q_status), tdb_quote(q_text)        src/libtetrisdb/schema.c   THE INJECTION GUARD
  snprintf(sql, ...)                            THE SQL IS BUILT HERE
    "insert into log values (%ld, %d, %ld, %s, %s);"
  tdb_submit(db, sql)                           src/libtetrisdb/db.c

tdb_submit()                                    src/libtetrisdb/db.c
  strdup, lock
  queue full / stopping / dead -> dropped++, return -1   never blocks the receive loop
  push onto ring, cond_signal, unlock, return   the receive loop goes straight back to recvfrom()

=================== thread boundary ===================

worker_main()                                   src/libtetrisdb/db.c   the only thread on the pipe
  dequeue()                                     blocks on the condvar until work arrives
  execute()
    tdb_proc_exec(sql)                          src/libtetrisdb/proc.c   THE SQL RUNS HERE
      write_all(in_fd, sql + "\n")              into the JVM's stdin
      read_line() until a line starts "<<END "  1 = ok, 0 = error, -1 = child died
    error   -> errors++, keep going             retrying cannot fix wrong SQL
    dead    -> tdb_proc_kill + tdb_proc_spawn   up to 3 restarts, then give up and drop
       |
[child] simpledb.PipeRunner                     db/src/java/simpledb/PipeRunner.java
  parser.processNextStatement(line)             auto-commit, FORCE flush to var/db_log/log.dat
  prints "<<END ok>>"
```

The thread boundary is the point of the design.
Above it is the receive loop, which must never block; below it is the single
thread allowed to drive the pipe, because the protocol has no request ids and
SimpleDB has no locking layer.

To answer the three questions this raises: the SQL text is built in
`mirror_write` (`src/tetrislogd/sink.c`), escaped by `tdb_quote`
(`src/libtetrisdb/schema.c`), and executed by `tdb_proc_exec`
(`src/libtetrisdb/proc.c`) on the worker thread. `tdb_submit` only queues.

### Shutdown

`SIGTERM` sets a flag, the loop drains what the kernel already queued, then
`tdb_stop` drains the statement queue and closes the child's stdin. Closing
stdin is what makes SimpleDB flush its dirty pages; signalling the JVM instead
would skip that. Final counters land in the last log line and the last row:
`dropped` records the channel lost, `db_dropped` records that never reached the
table, `db_errors` statements SimpleDB rejected. The lifetime `dropped` total
subsumes the window that was still open, so no final summary line is needed.

## Concurrency and load tests

The concurrency tests separate database allocation races from the encrypted gameplay load test.
They run production entry points rather than calling individual SQL statements directly.

### Registration race

The registration case in `tests/test_race_cond.c` starts 254 isolated users at once and runs the complete `auth_login()` gate for every user.
Each user sends `REGISTER` and immediately retries a `500` response, up to three registration attempts.
A `200` ends the authentication exchange successfully.
A `409` may mean that an earlier attempt committed before its response was lost, so that worker enters through `GUEST` to finish the full authentication loop.
After three `500` responses, the worker also enters through `GUEST`, matching the service's documented database-unavailable fallback.

The test allows individual registrations to fail or time out.
It queries the committed registrations after all 254 workers finish, sorts their IDs, and requires the committed suffix to contain no duplicate ID and no gap.
This exercises the named registration semaphore and the complete transaction retry loop inside `account_register()`.

Run the registration race with a live SocketRunner:

```sh
ant -f db/build.xml dist
TETRISH_REQUIRE_RUNNER=1 ./bin/tests/test_race_cond
```

### History race

The history case in `tests/test_race_cond.c` starts 254 processes at once and calls the complete `history_db_insert()` function in every process.
The history write contract is best-effort: the function returns `void`, bounds its semaphore wait and database exchange, retries database deadlock responses three times, and logs other failures before returning.
The race therefore permits rows to be missing after semaphore timeouts, database timeouts, connection failures, or rejected inserts.

Rows that commit must still have unique, consecutive IDs.
After all workers return, the test reads the history IDs in ascending order and rejects any duplicate or gap.
This proves that a failed or timed-out transaction cannot consume an ID and that concurrent successful transactions cannot reuse one.

Run the history race with a live SocketRunner:

```sh
ant -f db/build.xml dist
TETRISH_REQUIRE_RUNNER=1 ./bin/tests/test_race_cond
```

### Encrypted gameplay load test

`tests/test_load.c` tests the server at its full 254-session capacity through real TCP connections, secure handshakes, guest authentication, room joins, game starts, commands, encrypted state broadcasts, disconnects, and graceful daemon shutdown.
It runs three layouts: 254 players in one room, 254 one-player rooms, and 254 players distributed unevenly across 20 rooms.
Every connected client sends alternating movement commands at the configured interval, which defaults to 100 ms or 10 commands per second.
Every client must receive its join acknowledgement, an initial game state, and a game-state broadcast after the command load.
The full 254-client load test has completed a continuous one-hour run successfully.

The load test is part of `make test`, or it can run by itself:

```sh
make bin/tests/test_load
LOAD_IN_S=10 SETTLE_MS=8000 COMMAND_INTERVAL_MS=100 ONE_ROOM_ID=42 ./bin/tests/test_load
```

Reproduce the one-hour endurance run with:

```sh
LOAD_IN_S=3600 ./bin/tests/test_load
```

`LOAD_IN_S` controls the command-load duration in seconds.
`SETTLE_MS` controls how long each acknowledgement or broadcast phase may take.
`COMMAND_INTERVAL_MS` controls the delay between command batches.
`ONE_ROOM_ID` selects the room used by the single-room layout.
Set `TETRISH_TEST_VERBOSE=1` to retain client and daemon diagnostics.
