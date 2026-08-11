#ifndef TETRISH_BENCHMARK_H
#define TETRISH_BENCHMARK_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#define BENCHMARK_SCHEMA_VERSION "1.0.0"
#define BENCHMARK_MIN_SHORT_REPETITIONS 5

typedef struct
{
    uint64_t value_ns;
    uint64_t count;
} benchmark_histogram_bin_t;

typedef struct
{
    benchmark_histogram_bin_t *bins;
    size_t capacity;
    size_t used;
    uint64_t count;
    long double sum;
    long double sum_squares;
    uint64_t minimum_ns;
    uint64_t maximum_ns;
} benchmark_histogram_t;

typedef struct
{
    uint64_t count;
    uint64_t minimum_ns;
    uint64_t p50_ns;
    uint64_t p95_ns;
    uint64_t p99_ns;
    uint64_t p999_ns;
    uint64_t maximum_ns;
    double mean_ns;
    double standard_deviation_ns;
} benchmark_latency_summary_t;

typedef struct
{
    uint64_t attempted;
    uint64_t admitted;
    uint64_t completed;
    uint64_t failed;
    uint64_t timed_out;
    uint64_t disconnected;
    uint64_t dropped;
    uint64_t pending;
} benchmark_outcomes_t;

typedef struct
{
    char host[256];
    char os[256];
    char cpu[256];
    char memory[64];
    char compiler[128];
    char flags[256];
    char openssl[128];
    char java[128];
    char git_revision[64];
    int git_dirty;
} benchmark_environment_t;

typedef struct
{
    const char *name;
    uint64_t warmup_ns;
    uint64_t measurement_ns;
    unsigned repetitions;
    int endurance;
} benchmark_profile_t;

typedef struct
{
    uint64_t iterations;
    uint64_t disabled_duration_ns;
    uint64_t enabled_duration_ns;
} benchmark_instrumentation_overhead_t;

typedef enum
{
    BENCHMARK_PHASE_WARMUP,
    BENCHMARK_PHASE_MEASUREMENT
} benchmark_phase_t;

typedef int (*benchmark_phase_fn)(benchmark_phase_t phase, unsigned repetition,
                                  uint64_t duration_ns, void *context);

uint64_t benchmark_monotonic_now_ns(void);
void benchmark_histogram_init(benchmark_histogram_t *histogram,
                              benchmark_histogram_bin_t *storage,
                              size_t capacity);
int benchmark_histogram_record(benchmark_histogram_t *histogram,
                               uint64_t latency_ns);
int benchmark_histogram_summarize(const benchmark_histogram_t *histogram,
                                  benchmark_latency_summary_t *summary);
int benchmark_outcomes_reconcile(const benchmark_outcomes_t *outcomes);
int benchmark_profile_validate(const benchmark_profile_t *profile);
int benchmark_run_profile(const benchmark_profile_t *profile,
                          benchmark_phase_fn callback, void *context);
int benchmark_environment_capture(benchmark_environment_t *environment);
int benchmark_measure_instrumentation_overhead(
    uint64_t iterations, benchmark_instrumentation_overhead_t *result);
int benchmark_write_json(FILE *output, const char *benchmark_name,
                         const char *configuration_json, uint64_t duration_ns,
                         const benchmark_environment_t *environment,
                         const benchmark_outcomes_t *outcomes,
                         const benchmark_histogram_t *histogram);
void benchmark_write_summary(FILE *output, const char *benchmark_name,
                             const benchmark_outcomes_t *outcomes,
                             const benchmark_histogram_t *histogram);

#endif
