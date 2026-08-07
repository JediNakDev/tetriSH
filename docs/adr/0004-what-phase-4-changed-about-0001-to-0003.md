# ADR 0004: what Phase 4 changed about ADRs 0001 to 0003

Status: accepted.
Context: the `jedi/auth` branch - [#44](https://github.com/JediNakDev/tetriSH/issues/44), [#52](https://github.com/JediNakDev/tetriSH/issues/52), [#53](https://github.com/JediNakDev/tetriSH/issues/53), [#55](https://github.com/JediNakDev/tetriSH/issues/55), [#58](https://github.com/JediNakDev/tetriSH/issues/58), [#60](https://github.com/JediNakDev/tetriSH/issues/60).
Amends [ADR 0002](0002-starting-the-shared-socketrunner.md); confirms [ADR 0001](0001-tetrislogd-stays-on-piperunner.md) and [ADR 0003](0003-resolving-the-project-root.md).

## Decision

Phase 4 changed four things that ADRs 0001 to 0003 had written down.
They are recorded here, in one place, rather than by editing those three.

That is the point of this ADR.
While the work was in flight the three earlier records were edited in place to match the code: ADR 0003 was rewritten from "accepted" to "rejected before full implementation" with its three findings deleted, ADR 0002 grew a self-authored implementation note, and both 0001 and 0002 had their file references silently updated.
Those edits have been reverted.
An ADR is what was decided and why, not what the tree currently does, and a decision record that is rewritten to agree with the code cannot be used to review the code.

## Change 1: `tetrisdb.h` is now `pipe.h`

`include/libtetrisdb/tetrisdb.h` is `include/libtetrisdb/pipe.h`.

libtetrisdb grew a second contract in #44, so a header named after the library no longer said which of the two it was.
The names now match the split: `pipe.h` is a child process and a lossy queue, `socket.h` is one connection under a deadline.

ADR 0001 and ADR 0002 both refer to the old name.
They are correct as written and are left alone; this line is the forwarding address.

Both also ask that `tetrisdb.h`'s claim about closing stdin being "the only shutdown path that flushes dirty pages" be corrected where it stands.
That correction is made, in `pipe.h`.

## Change 2: `tdb_status_t` belongs to the wire, not to a transport

The two transports share the line protocol (`db/docs/c-daemon-integration.md` section 4), and `src/libtetrisdb/wire.c` implements it once for both.

Its header reached the statement-outcome enum by including `libtetrisdb/socket.h`, so `pipe/proc.h` transitively saw `tdb_socket_t`, `tdb_socket_exec` and `tdb_row_count`.
Both `wire.h` and `proc.h` carried comments claiming the compiler enforced the separation between the two paths.
It did not: the dependency ran one way, and only one way.

`tdb_status_t` now lives in `include/libtetrisdb/status.h`, which both transports and the wire include, and neither transport's header includes the other's.
The markers are the protocol, so the enum belongs to the protocol.

## Change 3: steps 6 to 8 of ADR 0002 live in libtetrisdb, not in the launcher

ADR 0002's step list reads as though `bin/tetrisdb` writes all eight steps.
It does not.
`tdb_runner_spawn()` and `tdb_runner_wait()` in `include/libtetrisdb/runner.h` own the argv, the fork, the `setsid` and the readiness poll.

The deciding reason is ADR 0001's own condition for accepting two runners at all: resolving and validating the `java` and jar pair belongs in `libtetrisdb`, shared with `tdb_start()`, so the version trap has one home.
Keeping the spawn in the launcher would have put one of the two spawn paths outside the library and given that trap two homes again.

The launcher keeps everything that is true of a tetriSH installation rather than of starting a runner: the lock, the `log`-table refusal, the semaphore, `tdb_ensure_table()`, `tauth_secret_provision()`, the socket unlink, the exit codes and the report.

Two consequences carry:

- The lock from step 1 reaches the JVM because `tdb_runner_spawn()` closes nothing but the standard descriptors, so the caller's lock fd must not be `FD_CLOEXEC` and must not be fd 0, 1 or 2.
  This is a prose obligation across a seam, and it forces an `F_DUPFD` dance in `src/tetrisdb/main.c`.
  It is a cost, not a design: see "Revisit if" below.
- `tests/test_db.c` starts its runner through the same two functions rather than its own `fork`/`exec`, so the argv the tests exercise is the argv the launcher uses.

## Change 4: ADR 0003 stands, and is now built

ADR 0003 is accepted, restored to "accepted", and implemented.

`tetrish_root()` and `tetrish_path()` are in `include/libcommon/root.h`.
`rc_load_root()` is spelled `rc_bind_root()`, because the string callback it would have wrapped was replaced by the typed layer in the consequences below.

Two details differ from the ADR's text, both deliberate:

- The candidate list is `$TETRISD_ROOT`, this executable's directory, **its parent**, then the working directory.
  The ADR names only the parent, which is right for `bin/tetrisd` and wrong for `./tetrish`, which is built to the root itself.
  Every candidate is still validated, so trying both is a superset rather than a loosening.
- The executable's directory comes from `_NSGetExecutablePath` on darwin and `/proc/self/exe` elsewhere.
  ADR 0003 finding 1 is that the previous attempt used `/proc/self/exe` alone, which does not exist on macOS, so on the only platforms this project builds on that step had never once run.

The marker is `sample.tetrishrc` rather than `.tetrishrc`: the latter is the file an operator edits and may be absent from a fresh checkout.

`bin/tetrisdb start` and `check` now resolve the root before reading either namespace, which is finding 2 closed - the one preflight with a human watching now fails at the point of the mistake instead of later on something unrelated.

The test suites that isolate themselves in a fixture directory set `TETRISD_ROOT` to it and drop a `sample.tetrishrc` there.
That is the ADR's own escape hatch used as intended: an explicit variable is a deliberate override, and a test is exactly that.

## Change 5: #53's one file pair is restored

`src/libtetrisauth/jwt_helper/` is gone.

base64url and the JSON reader are statics inside `src/libtetrisauth/jwt.c`, which is what #53 decided: "One file pair, `src/libtetrisauth/jwt.c` + `include/libtetrisauth/jwt.h`, with base64url and the JSON layer as statics inside it."
The split had exported `json_iter_t`, `json_member_t` and `json_kind_t` across two headers with one consumer each, against the same ticket's "never builds a value model".

`bin/test_jwt` still compiles the source and links `-lcrypto` only, so the portability claim stays a build failure rather than a review comment.

## Consequences

- `rc_load()` gains a typed layer, `rc_bind()`, because three readers - `src/tetrislogd/config.c`, `src/libtetrisdb/socket/runner.c` and `src/libtetrisauth/authconf.c` - had each rebuilt the same whole-string `strtol`, range check, fixed-size copy and first-bad-value report from the string callback.
  A reader declares an `rc_key_t` table instead of writing a callback.
  All three are converted.
- The player-name rule has one owner, `include/libcommon/playername.h`.
  It was written three times and the three disagreed: the client used `isalnum()`, which is locale-sensitive, so the client could accept a name the server then refused.
  `jwt.c` keeps a deliberate fourth copy, because it may include nothing outside OpenSSL.
- The `db_` namespace's defaults and bounds are in `include/libtetrisdb/dbconf.h`, once.
  They had been written three times across two libraries, with a comment in `authconf.c` saying plainly that nothing checked the copies agreed.
  A key its owner validates but does not consume - `db_timeout` for the launcher, `log_send_attempts` for tetrislogd - is `check_only` in the key table rather than a local called `ignored`.

## Revisit if

- The lock fd contract in change 3 causes a bug.
  It is the only part of ADR 0002's mechanism that crosses a seam as prose, and the alternative - `runner.h` owning the lockfile and the whole 1 to 8 ordering, with the launcher rendering a returned result - would also make the ordering testable by a call instead of by `tests/test_tetrisdb.c` re-encoding it as exit codes 20 to 28.
- Anything outside `bin/tetrisdb` needs a second `SocketRunner` spawn path, which is the condition change 3 was decided against.
- A second marker file is ever needed to identify a checkout, since `tetrish_root()` hard-codes `sample.tetrishrc` as the one fact that makes a directory this project.
