#ifndef TETRISH_BENCHMARK_LIFECYCLE_H
#define TETRISH_BENCHMARK_LIFECYCLE_H

#include <stddef.h>
#include <stdint.h>

#include "benchmark.h"

typedef enum
{
    BENCHMARK_LIFECYCLE_SHELL_SPAWN_AND_COMPLETION,
    BENCHMARK_LIFECYCLE_DAEMON_READINESS,
    BENCHMARK_LIFECYCLE_DATABASE_READINESS,
    BENCHMARK_LIFECYCLE_CONTROL_STATUS_IDLE,
    BENCHMARK_LIFECYCLE_CONTROL_STATUS_LOADED,
    BENCHMARK_LIFECYCLE_GRACEFUL_SHUTDOWN_IDLE,
    BENCHMARK_LIFECYCLE_GRACEFUL_SHUTDOWN_LOADED,
    BENCHMARK_LIFECYCLE_LOGGER_RESTART_READINESS,
    BENCHMARK_LIFECYCLE_DATABASE_RESTART_READINESS,
    BENCHMARK_LIFECYCLE_LOGGER_RECOVERY_FIRST_SUCCESS,
    BENCHMARK_LIFECYCLE_DATABASE_RECOVERY_FIRST_SUCCESS
} benchmark_lifecycle_operation_t;

typedef enum
{
    BENCHMARK_LIFECYCLE_ACTION_SUCCESS,
    BENCHMARK_LIFECYCLE_ACTION_FAILED,
    BENCHMARK_LIFECYCLE_ACTION_TIMED_OUT,
    BENCHMARK_LIFECYCLE_ACTION_DISCONNECTED
} benchmark_lifecycle_action_result_t;

typedef enum
{
    BENCHMARK_RESOURCE_SLOPE_STABLE,
    BENCHMARK_RESOURCE_SLOPE_NOISY,
    BENCHMARK_RESOURCE_SLOPE_GROWING
} benchmark_resource_slope_classification_t;

typedef struct
{
    uint64_t user_cpu_ns;
    uint64_t system_cpu_ns;
    uint64_t peak_memory_bytes;
    uint64_t descriptors;
    uint64_t processes;
    uint64_t threads;
    uint64_t voluntary_context_switches;
    uint64_t involuntary_context_switches;
} benchmark_lifecycle_resources_t;

typedef struct
{
    uint64_t first;
    uint64_t last;
    int64_t change_per_cycle;
    benchmark_resource_slope_classification_t classification;
} benchmark_resource_slope_t;

typedef benchmark_lifecycle_action_result_t (*benchmark_lifecycle_action_fn)(
    void *context);

const char *
benchmark_lifecycle_operation_name(benchmark_lifecycle_operation_t operation);
int benchmark_lifecycle_measure(benchmark_histogram_t *histogram,
                                benchmark_outcomes_t *outcomes,
                                benchmark_lifecycle_action_fn action,
                                void *context);
int benchmark_lifecycle_resource_slope(const uint64_t *samples, size_t count,
                                       benchmark_resource_slope_t *slope);
int benchmark_lifecycle_classify_resources(
    const benchmark_lifecycle_resources_t *samples, size_t count,
    benchmark_resource_slope_t *memory, benchmark_resource_slope_t *descriptors,
    benchmark_resource_slope_t *processes, benchmark_resource_slope_t *threads);

#endif
