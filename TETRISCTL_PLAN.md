# tetrisctl — Implementation Plan (Phase 1: client + lifecycle, Phase 2: TUI)

Scope: `bin/tetrisctl` grows a second face. The existing argv CLI is unchanged in
behaviour and gains four verbs; a bare invocation opens a live ncurses console
built on `libtetrisui`, from which the admin can also start and stop the daemons.

Target: `src/tetrisctl/`, `include/tetrisctl/`, `Makefile`, one new test.
No changes to `src/tetrisd/`, `src/tetrislogd/`, or `libtetrisui`.

---

## Decisions locked during design review

| # | Decision | Consequence |
|---|---|---|
| D1 | **One binary, two modes.** Bare `tetrisctl` opens the TUI; any argv command behaves exactly as today. | `bin/tetrisctl` links `-ltetrisui -lncurses`, so `Makefile:144`'s "tetrisu is the only binary that draws" stops being true and must be rewritten. Bare invocation currently prints usage and exits 2, so nothing scripted can notice the change. |
| D2 | **Live dashboard plus a persistent action list**, split top/bottom, full width. | One hand-drawn screen. The dashboard keeps the CLI's existing column layout verbatim, which a left/right split would have forced us to abandon at 80 columns. |
| D3 | **`libtetrisui` widgets are used as full-screen pages, never as panes.** | Sidesteps `frame_win()`'s unconditional `clear()` (`tetrisui.c:73`). No fork of vendored code; forms, confirms and progress panels take the whole terminal, return, and the dashboard repaints. |
| D4 | **Minimum terminal 24×60**, checked at startup. | Below it, refuse with a plain stderr line and exit 2, rather than let `frame_win()` return `NULL` halfway through a session. |
| D5 | **Kick names its victim by typed form**, never by selecting a live row. | A refreshing list moves rows under the cursor; a mis-aimed kick is unrecoverable. Local `0..255` validation before connecting, same rule and reasoning as `screens.c:153`. |
| D6 | **Blocking transport with a TUI-specific ~800 ms timeout.** | One transport implementation shared by both modes. Worst-case UI stall stays under one tick. `CTL_CLIENT_TIMEOUT_S` (5 s) remains correct for the CLI and is passed per-call rather than compiled in. |
| D7 | **The dashboard never exits on its own.** | On failure it keeps the last good snapshot, greys it, shows the resolved socket path, and retries on a 1/2/5 s backoff. Leave it open across a `tetrisd` restart and it reconnects. |
| D8 | **Starting a daemon execs `bin/dspawn2`**; tetrisctl never daemonises anything itself. | `dspawn2` stays the single owner of the double-fork, the pidfile and the `.err` redirection — all separately graded. The child's stdout and stderr are redirected onto a pipe first, or its messages smear across the ncurses screen. |
| D9 | **A start is confirmed by observation, not by exit status.** | `dspawn2`'s parent `exit(EXIT_SUCCESS)` fires after the *first* fork, before `execvp`. `waitpid` therefore proves nothing. tetrisd is confirmed by a `STATUS` that answers; tetrislogd by `var/run/tetrislogd.pid` appearing and `kill(pid,0)` succeeding. |
| D10 | **Stopping tetrisd stays on the control plane** (`SHUTDOWN`). **Stopping tetrislogd is `SIGTERM`, gated on corroboration.** | tetrislogd has no control channel. Before signalling we require both a live `var/run/tetrislogd.sock` and `kill(pid,0)` on the pidfile pid; then we wait for the socket to disappear as proof, and unlink the stale `.pid` ourselves. Refuse loudly if the pidfile is uncorroborated. |
| D11 | **Action entries are fixed in position and label**, dimmed and skipped when unavailable. | Nothing ever relabels under a 1 s refresh, so Enter cannot do the opposite of what was read — the same hazard that ruled out row selection in D5. |
| D12 | **Full CLI symmetry.** `start`/`stop <daemon>` gain argv forms; `shutdown` stays as an alias for `stop tetrisd`. | Every TUI action is scriptable, which is what makes a `tetris-up` builtin possible (`REQUIREMENTS.md:111`). `shutdown` is kept because `REQUIREMENTS.md:242/450/875` all name that spelling. |
| D13 | **Four source files; JSON is decoded into structs once.** | Both modes render from the same structs, so `tetrisctl rooms` and the dashboard cannot disagree. The stale-snapshot behaviour of D7 and the enablement logic of D11 both need a held, queryable snapshot. |
| D14 | **`--mock` backend plus a headless decoder test.** | The mock makes every failure state reachable by a flag instead of by killing daemons at the right moment. The decoder test covers the JSON path the mock bypasses, and needs no terminal, so unlike the GUI harnesses (`Makefile:208`) it joins `make test`. |
| D15 | **1 s tick, all three verbs, suspended behind modals, forced refresh on return.** | After a kick you never see the victim still listed. Merging the verbs into one `SNAPSHOT` was rejected — see Risk R1. |

### Facts established from the code (not assumptions)

- `ctl_dispatch` "always consumes `req->fd`" (`control_plane.h:281`) and closes it
  after replying. **One connection per command is forced**; there is no session to
  keep open and no push channel to listen on.
- `frame_win()` calls `clear(); refresh();` before every window
  (`tetrisui.c:73-75`). Any `libtetrisui` widget blanks the whole terminal.
- `TETRISUI_MAX_ITEMS` is 16 and `tetrisui_menu` returns `-1` above it
  (`tetrisui.h:21`, `tetrisui.c:96`).
- `g_body` is `CTL_MAX_FRAME / 2` = 32768 bytes and `BODY_APPEND` returns `-1`
  → 500 rather than emit a truncated array (`control_plane.c:483-492`).
- `MAX_ROOMS` and `MAX_SESSIONS` are both 254; `MAX_PLAYER_NAME` is 16
  (`libcommon/limits.h:38-39,55`). `json_escape` worst case is 6 bytes per byte
  (`control_plane.c:529`).
- `dspawn2` writes `var/run/<name>.pid` and appends stdout+stderr to
  `var/log/<name>.err`, refuses a second copy via `kill(pid,0)`, and deliberately
  does **not** `chdir("/")` — so it resolves those paths against the caller's cwd.
- `dspawn2`'s `already_running()` prints to **stderr**, in the parent, before any
  fork (`dspawn2.c:22`).
- tetrislogd handles `SIGINT`/`SIGTERM` as a graceful stop and `SIGHUP` as a log
  reopen, and unlinks `var/run/tetrislogd.sock` on the way out
  (`tetrislogd/main.c:153-154`, `sink.c:403,474`).
- tetrisd's `SIGTERM` handler and the `SHUTDOWN` verb converge on the same quit
  pipe (`tetrisd.c:69`), so the control-plane path is not a lesser stop.
- Nobody unlinks `var/run/*.pid`. `already_running()` tolerates staleness via
  `kill(pid,0)` but never cleans it.
- **ADR 0003 is accepted but unimplemented.** `tetrish_root()`, `tetrish_path()`
  and `rc_load_root()` appear nowhere in `src/` or `include/`. The live idiom is
  `ctl_socket_path()`'s hand-rolled `getenv("TETRISD_ROOT")` with a `"."` fallback
  (`control_plane.h:117-134`).
- `tetrisu` establishes the precedents this plan follows: a mock backend behind
  the real interface (`mock.c`), a six-way file split with a rationale line each
  (`tetrisu.c:9-16`), and `signal(SIGPIPE, SIG_IGN)` at startup (`tetrisu.c:118`).

### Open decisions — assumed defaults, override if you disagree

| # | Question | Assumed default | Where it bites |
|---|---|---|---|
| O1 | Bare invocation with stdout not a tty? | **Usage + exit 2**, as today. Never `initscr()` into a pipe. | §2.1 |
| O2 | `--json` with no command? | **Usage + exit 2.** It expresses CLI intent with nothing to run; silently opening a TUI would be worse. `--socket PATH` *is* honoured in TUI mode. | §1.4 |
| O3 | Which actions confirm? | **Stop tetrisd, stop tetrislogd, kick.** Start is not destructive and does not prompt. | §2.4 |
| O4 | Kick form prefilled? | **Blank.** Prefilling plus habit turns Enter-Enter into kicking a stranger. | §2.4 |
| O5 | Reload, which the daemon answers 501 (`control_plane.c:633`)? | **Listed, permanently dimmed**, labelled `not implemented (501)`. Hiding it makes the 501 a surprise later. | §2.3 |
| O6 | Terminal resized below the floor mid-session? | **In-pane "terminal too small" on `KEY_RESIZE`**, redraw when it grows again. Exiting is a startup-only response. | §2.2 |
| O7 | Where does the child's cwd come from before `execvp`? | **`chdir()` to the resolved root in the child.** `dspawn2` keeps the caller's cwd by design, so a tetrisctl launched from elsewhere would otherwise scatter pidfiles. | §1.3 |
| O8 | Root resolution for the new code? | **Reuse the `ctl_socket_path()` idiom**, factored out as `ctl_root()`. Implementing ADR 0003's helpers is a separate change and should not ride along here. | §1.3 |
| O9 | Status bar contents? | `tetrisui_set_status("tetrisctl", <resolved socket path>, "live" \| "unreachable")`. | §2.2 |
| O10 | TUI exit code? | **Always 0 on Quit.** Interactive sessions have no refusal to report. | §2.1 |
| O11 | Audit logging to tetrislogd? | **Out of scope**, explicitly. `REQUIREMENTS.md:470` leaves it optional. Worth revisiting once lifecycle actions exist, since they are the most audit-worthy thing the tool does. | — |

---

## Phase 1 — Client and lifecycle (no ncurses; headless and testable)

Everything in this phase is reachable from the argv CLI and verifiable without a
terminal. Phase 2 adds no new capability, only a face.

### 1.1 `include/tetrisctl/ctl_client.h` — the snapshot model

```c
typedef struct { long uptime; int sessions; int rooms; } CtlStatus;

typedef struct {
    int  id, members, owner;      /* owner < 0 -> none */
    char phase[16];
} CtlRoom;

typedef struct {
    int  room, player, pid, score, lines;   /* room < 0 -> lobby */
    bool is_owner;
    char name[MAX_PLAYER_NAME];   /* the constant already includes the NUL */
} CtlPlayer;

typedef struct {                  /* what the dashboard holds and greys */
    CtlStatus status;
    CtlRoom   rooms[MAX_ROOMS];
    CtlPlayer players[MAX_SESSIONS];
    int       n_rooms, n_players;
    time_t    taken;              /* 0 = never populated */
    bool      stale;
} CtlSnapshot;
```

Arrays are sized from the same constants the daemon fills them from, so the
client cannot under-allocate. ~12 KB as a static; not worth heap.

```c
int ctl_request(const char *sock, const char *method, const char *path,
                int timeout_ms, char *body, size_t body_cap, int *status);

int ctl_decode_status (const char *body, CtlStatus *out);
int ctl_decode_rooms  (const char *body, CtlRoom   *out, int cap);  /* -> count */
int ctl_decode_players(const char *body, CtlPlayer *out, int cap);  /* -> count */
```

`ctl_request` is the whole of today's `main()` transport section
(`tetrisctl.c:242-408`) lifted intact, with the timeout as a parameter instead of
`CTL_CLIENT_TIMEOUT_S`. The existing framing helpers in `control_plane.h` are
reused unchanged.

The JSON reader (`tetrisctl.c:78-168`) moves here as-is. It is substring-based
rather than a real parser, which is sound only because `json_escape` runs on the
daemon before every name is embedded — a name containing `","score":9999` arrives
as `\",\"score\":9999`, in which the literal `"score":` never appears. **That
invariant lives in a different file from the code depending on it**, which is
precisely why §1.5 pins it with a test.

### 1.2 `src/tetrisctl/ctl_client.c`

Transport plus decode. No terminal, no `printf`, no process management. The
`--mock` backend (§2.5) substitutes itself at this boundary, so everything above
is identical in both modes.

### 1.3 `include/tetrisctl/ctl_lifecycle.h` / `src/tetrisctl/ctl_lifecycle.c`

```c
typedef enum { DAEMON_TETRISD, DAEMON_TETRISLOGD } Daemon;

typedef void (*CtlStepFn)(int index, int ok, void *ctx);  /* progress callback */

int  ctl_root(char *out, size_t cap);          /* the ctl_socket_path idiom, factored */
bool ctl_probe(Daemon d, pid_t *pid_out);      /* is it up, and as what pid */
int  ctl_start(Daemon d, CtlStepFn step, void *ctx, char *err, size_t err_cap);
int  ctl_stop_logd(CtlStepFn step, void *ctx, char *err, size_t err_cap);
```

The `CtlStepFn` callback is why this file has no ncurses in it: the CLI passes a
function that prints a line, the TUI passes one that calls
`tetrisui_progress_step`. Same sequence, two renderings, one implementation.

`ctl_start` in order:

0. **Probe first.** If the daemon is already up, return `CTL_START_ALREADY`
   without spawning. Found during implementation: the confirm step in 4 passes
   on its first poll against a daemon that was already there, so without this
   the command reports a successful spawn that `dspawn2` in fact refused.
   Already-up is success — `start` asks for a running daemon and there is one —
   but it is said out loud rather than papered over.
1. `pipe()` for the child's diagnostics.
2. `fork()`. In the child: `chdir(root)` (O7), `dup2` the pipe onto fds 1 and 2
   — **before** anything can write to the terminal — then
   `execvp("bin/dspawn2", {"bin/dspawn2", "bin/tetrisd", NULL})`.
3. Parent closes the write end, reaps the first-fork exit, drains the pipe. Any
   text there is `dspawn2` talking, most usefully `already running (pid N)`.
4. Confirm by observation (D9), polling every 200 ms to a ~3 s ceiling.
   tetrisd: a `STATUS` that answers. tetrislogd: pidfile present and
   `kill(pid,0)` clean.
5. On timeout, report the elapsed limit and point at `var/log/<name>.err`, which
   is where `dspawn2` has been sending the daemon's own complaint all along.

`ctl_probe` for tetrislogd is filesystem-only — pidfile plus a zero-length
datagram to `var/run/tetrislogd.sock` — so the Processes block still renders when
every daemon is down, which is exactly when it is worth reading.

`ctl_stop_logd` refuses unless both corroborating signals agree (D10), then
`SIGTERM`, then waits for the `.sock` to vanish, then unlinks the `.pid`.

### 1.4 `src/tetrisctl/tetrisctl.c` — argv surface

Unchanged verbs: `status`, `shutdown`, `rooms`, `players`, `kick`, `reload`, and
the `--json` / `--socket` / `-h` flags. Formatters keep printing exactly what they
print today, but read from the decoded structs rather than from JSON directly.

New:

```
tetrisctl start tetrisd | tetrislogd
tetrisctl stop  tetrisd | tetrislogd
```

`stop tetrisd` and `shutdown` route to one `SHUTDOWN` call site — two spellings,
one implementation. Exit codes are unchanged and now cover the new verbs:
0 success, 1 refused, 2 usage, 3 could not connect. A start that spawns but never
confirms exits 3, because the failure is "it is not answering", not "it said no".

### 1.5 `tests/test_ctl_client.c` — the decoder test

Headless, links `ctl_client.c` and nothing else, joins `make test` alongside the
existing `test_ctl` (`Makefile:205`). Cases:

- **Empty array** `"[]"` → count 0, not 1.
- **Missing key** → `json_int` fallback and `json_str` false, which the `owner < 0`
  → `"-"` rendering depends on (`tetrisctl.c:198-203`).
- **Escaped name** — feed `x\",\"score\":9999` and assert `score` still decodes
  from the real field. This is the test that fails if anyone deletes
  `json_escape` from `control_plane.c`.
- **Item truncation** — `json_each` caps an element at 1024 bytes
  (`tetrisctl.c:153-156`); the real worst case is ~187. Assert a realistic maximum
  element survives intact, so adding a field later trips a check instead of
  silently losing the tail.
- **Full array** — 254 elements neither overrun nor stop early.

### 1.6 Phase 1 exit criteria

- `tetrisctl status|rooms|players|kick|shutdown` produce byte-identical output to
  the current binary.
- `tetrisctl start tetrisd` on a stopped system reports OK and leaves a daemon
  that answers `tetrisctl status`.
- `tetrisctl start tetrisd` on a running system surfaces `dspawn2`'s
  `already running` text and exits non-zero.
- `tetrisctl stop tetrislogd` with a hand-corrupted pidfile refuses and says why.
- `make test` runs `test_ctl_client` green.

---

## Phase 2 — TUI

### 2.1 Entry

`main()` with zero non-flag arguments and `isatty(STDOUT_FILENO)` true (O1)
calls into `ctl_tui.c`. `signal(SIGPIPE, SIG_IGN)` first, as `tetrisu.c:118`
does and for the same reason. `tetrisui_init()`, run, `tetrisui_shutdown()`,
return 0 (O10).

### 2.2 `src/tetrisctl/ctl_tui.c` — the dashboard

```
┌─ tetrisctl ─ live ─────────────────────────────────────────────┐
│ PROCESS     STATE  PID    UPTIME                               │
│ tetrisd     up     8800   4m12s                                │
│ tetrislogd  down   -      -                                    │
│                                                                │
│ ID    PHASE     MEMBERS  OWNER                                 │
│ 1     PLAYING   3        p2                                    │
│                                                                │
│ ROOM  PLAYER  PID   OWNER  SCORE  NAME                         │
│ 1     2       8814  yes    1200   Player 2                     │
│ 1     3       8815  no      400   Player 3                     │
└────────────────────────────────────────────────────────────────┘
┌─ actions ──────────────────────────────────────────────────────┐
│   Start tetrisd                              (dim: already up) │
│ > Stop tetrisd                                                 │
│   Start tetrislogd                                             │
│   Stop tetrislogd                            (dim: not running)│
│   Kick a player                                                │
│   Reload config                              (dim: 501)        │
│   Quit                                                         │
└────────────────────────────────────────────────────────────────┘
█ tetrisctl | var/run/tetrisd.ctl | live | refreshed 0.4s ago    █
```

Hand-drawn with `newwin`/`box`/`mvwprintw`, **not** via `frame_win` (D3). Two
windows, created once, redrawn per tick — never one window per frame, the same
discipline `draw_wait` states at `screens.c:168`.

tetrisd's up/uptime comes from whether `STATUS` answered, which outranks the
pidfile; tetrislogd's comes from `ctl_probe`.

The Processes block sits above the game data because it explains the dim states
below it, and because when everything is down it is the only block with content.

### 2.3 Refresh and failure (D6, D7, D15)

```
tick (1 s):  STATUS -> ROOMS -> PLAYERS -> draw
key:         draw immediately, no request
modal open:  refresh suspended; one forced tick on return
failure:     keep last snapshot, mark stale, grey it, banner, backoff 1/2/5 s
```

`wtimeout(win, 1000)` on the dashboard window; `ERR` from `wgetch` means the
second elapsed. No `poll()` — there is no second fd to wait on, which is the one
way this screen is simpler than `screen_wait_start`.

Arrow keys move the action cursor, skipping dim entries. Enter fires. `q` quits.

### 2.4 Actions

Each opens a full-screen `libtetrisui` page, returns, and the dashboard repaints:

| Action | Page | Then |
|---|---|---|
| Start tetrisd / tetrislogd | `tetrisui_progress_begin/step/end` driven by `CtlStepFn` | forced refresh |
| Stop tetrisd | `tetrisui_confirm` → `SHUTDOWN` | dashboard stays open and goes UNREACHABLE (D7) |
| Stop tetrislogd | `tetrisui_confirm` → progress panel | forced refresh |
| Kick | `tetrisui_form` (Room, Player), blank (O4) → `tetrisui_confirm` | forced refresh |
| Reload | — | dim, unreachable (O5) |

Errors surface through `tetrisui_message`. A 404 from a kick whose target already
left is a normal outcome and reads as one, not as a fault.

### 2.5 `--mock [scenario]`

Substitutes `ctl_client`'s transport, mirroring `tetrisu`'s `mock.c` and its
"unknown name is an error, not a silent fallback" rule (`tetrisu.c:48-50`).

| Scenario | Produces |
|---|---|
| `normal` | populated dashboard, everything up |
| `down` | UNREACHABLE banner, backoff, dim actions |
| `slow` | responses past the 800 ms timeout → stale-data path |
| `spawnfail` | `ctl_start` confirmation timeout → progress step FAILED |

### 2.6 Phase 2 exit criteria

- All four mock scenarios render their intended state.
- A real kick performed from the TUI is gone from the list on the very next
  frame the user sees.
- `tetrisd` killed externally flips the dashboard to UNREACHABLE within ~3 s and
  back to live within ~1 s of being restarted, with no restart of tetrisctl.
- 24×60 works; 23×60 refuses at startup and reports why.

---

## Makefile changes

```make
# tetrisctl draws too, as of the TUI mode: bare `tetrisctl` opens an ncurses
# console. The argv path never calls into it, so the CLI keeps working on a
# host with no terminal, but the link is unconditional.
$(BIN_DIR)/tetrisctl: LDLIBS += -ltetrisui -lncurses
$(BIN_DIR)/tetrisctl: src/tetrisctl/tetrisctl.c src/tetrisctl/ctl_client.c \
                      src/tetrisctl/ctl_lifecycle.c src/tetrisctl/ctl_tui.c \
                      $(LIBS) $(HEADERS)
```

The explicit source list stays explicit for the reason already recorded at
`Makefile:130-133` — wildcarding `src/tetrisctl/` would drag `control_plane.c`
into the CLI. That comment now guards four files instead of one and should say so.
`Makefile:144`'s claim about tetrisu must be corrected in the same change.

---

## What is explicitly not in this plan

- **Audit logging** to tetrislogd (O11).
- **`reload`** actually doing anything. It stays a 501.
- **`drain`**, per-room snapshots, and the other extensions at
  `REQUIREMENTS.md:803-807`.
- **Implementing ADR 0003.** The new code follows the live idiom and the debt is
  recorded rather than paid here (O8).
- **Any change to `libtetrisui`.** If a widget does not fit, the answer is a
  local hand-drawn screen, not a fork of vendored code.

---

## Risks

**R1 — the combined-snapshot temptation.** Merging `STATUS`+`ROOMS`+`PLAYERS`
into one verb would cut three connections per tick to one and make all panes
atomic. It was rejected on arithmetic: combined worst case is ~41 KB against
`g_body`'s 32 KB, so it would answer 500 at full capacity where three separate
calls survive. Anyone revisiting this must enlarge `g_body` first and will still
meet a ceiling at `CTL_MAX_FRAME`.

**R2 — `tetrisctl players` already 500s on a full server.** 254 sessions ×
~187 bytes of worst-case escaped name ≈ 47 KB > 32 KB. Pre-existing, not caused
by this work, and it fails in the right direction — `BODY_APPEND` refuses to
truncate (`control_plane.c:476-492`) — but the dashboard will inherit it and show
an error where the player list should be. Fix is a larger `g_body` or pagination;
either is a separate change.

**R3 — pid reuse.** D10's corroboration narrows the window but does not close it.
A pidfile whose pid has been recycled *and* a live logd socket would have to
coexist for a mis-signal, which requires two failures at once. Accepted, and the
refusal path is loud enough that the operator can clean up by hand.

**R4 — ncurses in the break-glass binary.** `tetrisctl shutdown` is the command
that must work when everything else is on fire, and it now lives in a binary
linked against ncurses. The argv path never calls `initscr()`, so the risk is
link-time and startup-time only, but it is a real widening of what has to be
intact for the emergency command to run. Separating the TUI into its own binary
remains the escape hatch if this ever bites.

**R5 — terminal ownership during a spawn.** If the `dup2`-onto-a-pipe in
`ctl_start`'s child is ever wrong or incomplete, `dspawn2`'s stderr lands on the
ncurses screen and corrupts it. The redirect happens before anything else in the
child for that reason, and the `--mock spawnfail` scenario exercises the path
that reports it.
