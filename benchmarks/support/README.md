# Benchmark support contract

`benchmark.c` is the shared measurement foundation for benchmark families.
It is intentionally separate from production libraries and from ordinary correctness targets.

## Timing and phases

`benchmark_monotonic_now_ns()` uses `CLOCK_MONOTONIC_RAW` when the platform provides it and falls back to `CLOCK_MONOTONIC`.
`benchmark_run_profile()` invokes a separate warm-up and measurement callback for every repetition.
Short profiles are rejected unless they request at least five independent repetitions.
Endurance profiles may request one repetition.
The callback owns the workload and must run for the requested duration, which keeps the foundation independent of any one event loop.

## Histograms and statistics

The caller supplies histogram storage, so memory use has an explicit bound and recording performs no allocation.
Bins retain every distinct nanosecond value and its count in ascending order.
Recording a new distinct value returns `-1` when storage is full instead of silently merging or dropping it.
Repeated values remain recordable after capacity is reached.

Percentiles use the nearest-rank definition: the value at rank `ceil(p * count)` in the ordered samples.
Mean and population standard deviation are calculated from all admitted samples.
The raw `[value_ns, count]` bins in the JSON result are sufficient to reconstruct every reported statistic.

## Outcome reconciliation

`attempted` is the offered load.
Every attempt must be either `admitted` or `dropped`.
Every admitted operation must be exactly one of `completed`, `failed`, `timed_out`, `disconnected`, or `pending` at the reporting boundary.
`benchmark_outcomes_reconcile()` rejects any result that violates those equations, and the JSON writer refuses to emit it.

## Results and repetitions

The machine-readable schema is [`result-schema-v1.json`](result-schema-v1.json).
Each independent repetition is one JSON document and should be retained as a separate file rather than overwriting an earlier run.
A short profile therefore produces at least five result documents.
The `configuration` argument to `benchmark_write_json()` must be a valid JSON object supplied by the benchmark family.
Human output comes from `benchmark_write_summary()` and is never the input to another tool.

Environment capture records host, OS and kernel, CPU, physical memory, compiler, build flags, OpenSSL, Java, git revision, and dirty state.
Build targets should define `BENCHMARK_BUILD_FLAGS` to the effective compiler flags when compiling a benchmark binary.

## Instrumentation overhead

`benchmark_measure_instrumentation_overhead()` runs the same deterministic loop with histogram recording disabled and enabled.
It reports both raw durations and applies no machine-dependent pass threshold.
Benchmark families can publish the observed difference alongside representative profiles.

## Same-host revision comparison

`baseline_comparison.c` compares the retained raw repetitions from two revisions.
Each repetition carries an exact environment fingerprint and workload/configuration fingerprint.
The comparison refuses environment or configuration mismatches, including cross-host runs.

Run the baseline revision on an otherwise-idle host and retain every JSON result file.
Check out the candidate revision on that same host, use the same benchmark profile and retain every resulting JSON file.
Parse those files into `benchmark_baseline_run_t` values, then call `benchmark_baseline_compare()` and `benchmark_baseline_write_json()`.
The report keeps every repetition, compares medians, reports population standard deviation, and writes the configured review budget for each metric.
Budgets only set `review_requested`; they never modify or discard the raw files.
