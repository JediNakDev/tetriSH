# Test suite layout

Tests are grouped by the boundary they exercise and the execution profile they require.
All compiled test executables are written to `../bin/tests/`; production executables remain directly under `../bin/`.

| Folder         | Purpose                                                                                 | Default target          |
| -------------- | --------------------------------------------------------------------------------------- | ----------------------- |
| `unit/`        | Deterministic library or component logic without production processes                   | `make test-unit`        |
| `integration/` | Multiple components joined through real crypto, IPC, filesystem, or database boundaries | `make test-integration` |
| `e2e/`         | User and operator journeys through production binaries                                  | `make test-e2e`         |
| `stress/`      | Capacity, concurrency races, hostile peers, saturation, and endurance correctness       | `make test-stress`      |
| `manual/`      | Visual terminal harnesses that require human inspection                                 | `make test-ui`          |
| `fuzz/`        | Future coverage-guided parser and frame-decoder targets                                 | dedicated fuzz profiles |
| `fixtures/`    | Future reusable input, key, certificate, and regression corpus data                     | not executable          |
| `support/`     | Shared runner and assertion support                                                     | not executable          |

`make test` aliases `make test-fast` and runs unit, integration, and short end-to-end correctness suites.
It intentionally excludes stress, endurance, manual visual checks, and benchmarks.

`make test-full` builds every required binary before execution, requires the live database runner, and adds stress plus the deterministic renderer fixtures and scripted playthrough.
`make test-live-runner` explicitly requires the database-backed cases that may be unavailable in reduced CI environments.
`make test-sanitizer` clean-builds and runs the fast profile under AddressSanitizer and UndefinedBehaviorSanitizer.
`make test-fuzz-smoke` sends 10,000 deterministic malformed frames through both HTTTP parsers.
`make test-endurance` runs the 254-client load scenario for one hour.
`make test-coverage` writes line and branch reports to `coverage/`, including `uncovered-error-paths.txt` for diagnostic review.
Coverage is diagnostic and has no pass percentage.
`make test-runner-selftest` verifies malformed summaries, inconsistent counts, non-zero exits, undeclared skips, and timeouts are rejected.
`make test-ci` retains the reduced dependency behavior for environments without the database JAR.

Every automated profile uses a monotonic per-suite deadline, validates exactly one machine-readable case summary, and terminates the suite process group after success, failure, or timeout.
`TEST_TIMEOUT_S` overrides the ordinary 120-second suite deadline.

Benchmarks live under `../benchmarks/` because they measure performance and do not define ordinary correctness gates.

## Note

- #85 - [test_load.c](/Users/jedi/Documents/programming/tetriSH/tests/stress/test_load.c): 254 encrypted clients, multiple room layouts, command reconciliation, progress heartbeats, graceful shutdown.
- #86 - [test_ctl_saturation.c](/Users/jedi/Documents/programming/tetriSH/tests/stress/test_ctl_saturation.c): control-plane availability and shutdown across handshake, authentication, room, command, disconnect, logger, and DB saturation.
- #87 - [test_lifecycle_resources.c](/Users/jedi/Documents/programming/tetriSH/tests/stress/test_lifecycle_resources.c): repeated daemon lifecycles, FD/thread/process cleanup, socket removal, and bounded memory growth.
- #88 - [test_logd.c](/Users/jedi/Documents/programming/tetriSH/tests/integration/test_logd.c): datagram ordering, empty/max payloads, hostile-byte sanitization, and oversized-message rejection.
- #89 - [test_logd_stress.c](/Users/jedi/Documents/programming/tetriSH/tests/stress/test_logd_stress.c): logger saturation, drop accounting, restart, rotation, shutdown drain, and prompt post-shutdown sends.
- #90 - [test_db.c](/Users/jedi/Documents/programming/tetriSH/tests/integration/test_db.c): PipeRunner memory ownership, bounded queue admission, serialization, concurrent submissions, and shutdown reconciliation.
- #91 - [test_db.c](/Users/jedi/Documents/programming/tetriSH/tests/integration/test_db.c): PipeRunner readiness, probe, child-death, respawn, stalled-operation deadlines, accounting, and cleanup.
- #92 - [test_db.c](/Users/jedi/Documents/programming/tetriSH/tests/integration/test_db.c) and [test_db_wire_fuzz_smoke.c](/Users/jedi/Documents/programming/tetriSH/tests/fuzz/test_db_wire_fuzz_smoke.c): fragmented/coalesced DB frames, EINTR, short writes, malformed markers, truncation, and bounded bodies.
- #93 - [test_db.c](/Users/jedi/Documents/programming/tetriSH/tests/integration/test_db.c): SocketRunner ownership contention, stale sockets, clean and forced restart, lock release, and recovery.
- #94 - [test_session.c](/Users/jedi/Documents/programming/tetriSH/tests/integration/test_session.c): pre-handshake API rejection, replay detection, HMAC tampering, and ordered secure frames.
- #95 - [test_race_cond.c](/Users/jedi/Documents/programming/tetriSH/tests/stress/test_race_cond.c): 254-worker registration, distinct/shared login races, history allocation, deterministic seeds, deadlines, and runner restart.
- #96 - [test_shell_job_control.c](/Users/jedi/Documents/programming/tetriSH/tests/e2e/test_shell_job_control.c): SIGINT handling, background jobs, redirection, failed execution recovery, and bounded process cleanup.
- #97 - [test_htttp_fuzz_smoke.c](/Users/jedi/Documents/programming/tetriSH/tests/fuzz/test_htttp_fuzz_smoke.c), [test_auth_protocol_fuzz_smoke.c](/Users/jedi/Documents/programming/tetriSH/tests/fuzz/test_auth_protocol_fuzz_smoke.c), and [test_db_wire_fuzz_smoke.c](/Users/jedi/Documents/programming/tetriSH/tests/fuzz/test_db_wire_fuzz_smoke.c): deterministic malformed/valid HTTTP, JWT, secure-frame, configuration, and DB-wire fuzzing.
- #107 - [test_playable_journey.c](/Users/jedi/Documents/programming/tetriSH/tests/e2e/test_playable_journey.c): production-binary startup, authentication, room/game journey, gameplay, line clearing, and clean client exit.
- #108 - [test_tetrisd_signals.c](/Users/jedi/Documents/programming/tetriSH/tests/e2e/test_tetrisd_signals.c): valid/invalid SIGHUP reload, SIGUSR1 state snapshots, active-client preservation, and broken-client broadcasts.
- #109 - No valid test was added. The production system lacks deterministic board setup and observable cross-room garbage IPC, so a meaningful boundary test could not be written without inventing a test-only protocol.
- #110 - [test_tetrisd_signals.c](/Users/jedi/Documents/programming/tetriSH/tests/e2e/test_tetrisd_signals.c): hostile/disconnected TCP clients and continued service for healthy clients and the control plane.
- #113 - [test_htttp_conformance.c](/Users/jedi/Documents/programming/tetriSH/tests/e2e/test_htttp_conformance.c): production HTTTP methods, headers, malformed requests, status codes, and command endpoints.

All test executables are integrated under `bin/tests/`. Several are intentionally red because they expose production behavior that is still missing.
