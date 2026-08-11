#ifndef TETRISH_BENCHMARK_BASELINE_COMPARISON_H
#define TETRISH_BENCHMARK_BASELINE_COMPARISON_H

#include <stddef.h>
#include <stdio.h>

typedef enum
{
    BENCHMARK_BASELINE_THROUGHPUT,
    BENCHMARK_BASELINE_P50_LATENCY,
    BENCHMARK_BASELINE_P99_LATENCY,
    BENCHMARK_BASELINE_P999_LATENCY,
    BENCHMARK_BASELINE_MAXIMUM_LATENCY,
    BENCHMARK_BASELINE_DROPS,
    BENCHMARK_BASELINE_PEAK_MEMORY,
    BENCHMARK_BASELINE_CPU,
    BENCHMARK_BASELINE_CONTEXT_SWITCHES,
    BENCHMARK_BASELINE_RECOVERY_DURATION,
    BENCHMARK_BASELINE_METRIC_COUNT
} benchmark_baseline_metric_t;

typedef struct
{
    const char *environment_key;
    const char *configuration_key;
} benchmark_baseline_identity_t;

typedef struct
{
    benchmark_baseline_identity_t identity;
    double values[BENCHMARK_BASELINE_METRIC_COUNT];
} benchmark_baseline_run_t;

typedef struct
{
    int enabled;
    double maximum_regression_percentage;
} benchmark_baseline_budget_t;

typedef struct
{
    double baseline_median;
    double candidate_median;
    double absolute_delta;
    double percentage_delta;
    double baseline_standard_deviation;
    double candidate_standard_deviation;
    int percentage_defined;
    int exceeds_budget;
} benchmark_baseline_metric_comparison_t;

typedef struct
{
    benchmark_baseline_metric_comparison_t
        metrics[BENCHMARK_BASELINE_METRIC_COUNT];
    int review_requested;
} benchmark_baseline_comparison_t;

const char *benchmark_baseline_metric_name(benchmark_baseline_metric_t metric);
int benchmark_baseline_compare(const benchmark_baseline_run_t *baseline,
                               size_t baseline_count,
                               const benchmark_baseline_run_t *candidate,
                               size_t candidate_count,
                               const benchmark_baseline_budget_t *budgets,
                               benchmark_baseline_comparison_t *comparison);
int benchmark_baseline_write_json(
    FILE *output, const benchmark_baseline_run_t *baseline,
    size_t baseline_count, const benchmark_baseline_run_t *candidate,
    size_t candidate_count, const benchmark_baseline_budget_t *budgets,
    const benchmark_baseline_comparison_t *comparison);

#endif
