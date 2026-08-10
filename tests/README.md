# Test suite layout

Tests are grouped by the boundary they exercise and the execution profile they require.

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

`make test-full` adds the stress suites.
`make test-live-runner` explicitly requires the database-backed cases that may be unavailable in reduced CI environments.
`make test-endurance` runs the 254-client load scenario for one hour.
`make test-ci` runs all automated correctness groups with CI dependency handling.

Benchmarks live under `../benchmarks/` because they measure performance and do not define ordinary correctness gates.
