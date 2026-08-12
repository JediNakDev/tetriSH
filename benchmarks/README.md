# Benchmark suite layout

Benchmarks are separate from correctness tests and never run as part of `make test`.

| Folder           | Measurements                                                                       |
| ---------------- | ---------------------------------------------------------------------------------- |
| `system/`        | Capacity, scaling, rate saturation, room layouts, tick cadence, and STATE fanout   |
| `logger/`        | Producer latency, record sizes, saturation, drops, and sink behavior               |
| `database/`      | PipeRunner enqueue and drain behavior plus SocketRunner round trips and contention |
| `auth/`          | Secure handshake, authentication operations, and concurrency storms                |
| `lifecycle/`     | Control-plane latency, startup, shutdown, recovery, and resource slope             |
| `battle_royale/` | Cross-room garbage IPC latency, throughput, and contention                         |
| `support/`       | Metrics, histograms, reconciliation, result schema, and baseline comparison        |

Benchmark targets will be added with their implementing issues.
They must emit machine-readable results and must not enforce cross-host timing thresholds in correctness CI.

The shared support API and versioned result contract are documented in [`support/README.md`](support/README.md).

## Note

- System reference metrics (#99) - Models 254-client reference load, room layouts, command outcomes, STATE cadence, disconnects, silence, and resource usage.
- Rate saturation and endurance (#100) - Records load sweeps and minute windows, detects saturation evidence, and reports throughput, latency, drops, disconnects, and shutdown duration.
- Lifecycle and recovery (#101) - Measures operation duration and outcomes for startup, readiness, control-plane calls, shutdown, restart, recovery, and resource-growth slopes.
- Logger performance (#102) - Models producer scaling, record sizes, sink speed, paused receivers, send latency, persistence outcomes, drops, and overload knees.
- PipeRunner performance (#103) - Separates queue admission latency from child execution, tracks queue occupancy, drops, completion, and shutdown drain behavior.
- SocketRunner performance (#104) - Models concurrency and payload sweeps, full request-response latency, observable phases, retries, commits, rejections, and timeouts.
- Authentication performance (#105) - Covers handshake, guest entry, login, registration, JWT operations, invalid workloads, fallback behavior, and concurrency storms.
- Baseline comparison (#106) - Compares repeated same-host results using medians, variance, absolute and percentage changes, and configurable review budgets.
- Tick stability and STATE fanout (#111) - Tracks tick cadence error, STATE delivery, missed or coalesced observations, slow-reader pressure, and healthy-client fanout.
- Battle Royale IPC (#112) - Models garbage-event admission, delivery, application, duplication, IPC queue pressure, target tick impact, command latency, and drain time.
- Shared benchmark foundation (#98) - Provides monotonic timing, bounded histograms, percentiles, outcome reconciliation, repetition control, environment capture, JSON output, and instrumentation-overhead measurement.

The binaries build under [`bin/benchmark/`](/Users/jedi/Documents/programming/tetriSH/bin/benchmark/).

These currently benchmark and validate the measurement contracts using synthetic inputs. They do not execute the full production workload runners.
