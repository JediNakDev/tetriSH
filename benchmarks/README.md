# Benchmark suite layout

Benchmarks are separate from correctness tests and never run as part of `make test`.

| Folder | Measurements |
| --- | --- |
| `system/` | Capacity, scaling, rate saturation, room layouts, tick cadence, and STATE fanout |
| `logger/` | Producer latency, record sizes, saturation, drops, and sink behavior |
| `database/` | PipeRunner enqueue and drain behavior plus SocketRunner round trips and contention |
| `auth/` | Secure handshake, authentication operations, and concurrency storms |
| `lifecycle/` | Control-plane latency, startup, shutdown, recovery, and resource slope |
| `battle_royale/` | Cross-room garbage IPC latency, throughput, and contention |
| `support/` | Metrics, histograms, reconciliation, result schema, and baseline comparison |

Benchmark targets will be added with their implementing issues.
They must emit machine-readable results and must not enforce cross-host timing thresholds in correctness CI.

The shared support API and versioned result contract are documented in [`support/README.md`](support/README.md).
