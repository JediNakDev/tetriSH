# Test suite layout

Tests are grouped by the boundary they exercise and the execution profile they require.
All compiled test executables are written to `../bin/tests/`; production executables remain directly under `../bin/`.

| Folder | Purpose | Default target |
| --- | --- | --- |
| `unit/` | Deterministic library or component logic without production processes | `make test-unit` |
| `integration/` | Multiple components joined through real crypto, IPC, filesystem, or database boundaries | `make test-integration` |
| `e2e/` | User and operator journeys through production binaries | `make test-e2e` |
| `stress/` | Capacity, concurrency races, hostile peers, saturation, and endurance correctness | `make test-stress` |
| `manual/` | Visual terminal harnesses that require human inspection | `make test-ui` |
| `fuzz/` | Future coverage-guided parser and frame-decoder targets | dedicated fuzz profiles |
| `fixtures/` | Future reusable input, key, certificate, and regression corpus data | not executable |
| `support/` | Shared runner and assertion support | not executable |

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
