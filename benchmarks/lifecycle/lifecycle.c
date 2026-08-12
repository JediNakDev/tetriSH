#include "lifecycle.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>

const char *
benchmark_lifecycle_operation_name(benchmark_lifecycle_operation_t operation)
{
    static const char *const names[] = {
        "shell_spawn_and_completion",
        "daemon_readiness",
        "database_readiness",
        "control_status_idle",
        "control_status_loaded",
        "graceful_shutdown_idle",
        "graceful_shutdown_loaded",
        "logger_restart_readiness",
        "database_restart_readiness",
        "logger_recovery_first_success",
        "database_recovery_first_success",
    };

    return operation >= BENCHMARK_LIFECYCLE_SHELL_SPAWN_AND_COMPLETION &&
                   operation <=
                       BENCHMARK_LIFECYCLE_DATABASE_RECOVERY_FIRST_SUCCESS
               ? names[operation]
               : NULL;
}

int benchmark_lifecycle_measure(benchmark_histogram_t *histogram,
                                benchmark_outcomes_t *outcomes,
                                benchmark_lifecycle_action_fn action,
                                void *context)
{
    benchmark_lifecycle_action_result_t result;
    uint64_t started;
    uint64_t finished;

    if (histogram == NULL || outcomes == NULL || action == NULL)
        return -1;
    started = benchmark_monotonic_now_ns();
    if (started == 0)
        return -1;
    result = action(context);
    if (result < BENCHMARK_LIFECYCLE_ACTION_SUCCESS ||
        result > BENCHMARK_LIFECYCLE_ACTION_DISCONNECTED)
        return -1;
    finished = benchmark_monotonic_now_ns();
    if (finished == 0 || finished < started ||
        benchmark_histogram_record(histogram, finished - started) != 0)
        return -1;

    outcomes->attempted++;
    outcomes->admitted++;
    switch (result)
    {
    case BENCHMARK_LIFECYCLE_ACTION_SUCCESS:
        outcomes->completed++;
        break;
    case BENCHMARK_LIFECYCLE_ACTION_FAILED:
        outcomes->failed++;
        break;
    case BENCHMARK_LIFECYCLE_ACTION_TIMED_OUT:
        outcomes->timed_out++;
        break;
    case BENCHMARK_LIFECYCLE_ACTION_DISCONNECTED:
        outcomes->disconnected++;
        break;
    }
    return benchmark_outcomes_reconcile(outcomes);
}

int benchmark_lifecycle_resource_slope(const uint64_t *samples, size_t count,
                                       benchmark_resource_slope_t *slope)
{
    int growing = 0;
    int noisy = 0;

    if (samples == NULL || slope == NULL || count < 2)
        return -1;
    memset(slope, 0, sizeof *slope);
    slope->first = samples[0];
    slope->last = samples[count - 1];
    if (slope->last >= slope->first)
    {
        uint64_t change = (slope->last - slope->first) / (count - 1);
        if (change > INT64_MAX)
            return -1;
        slope->change_per_cycle = (int64_t)change;
    }
    else
    {
        uint64_t change = (slope->first - slope->last) / (count - 1);
        if (change > (uint64_t)INT64_MAX + 1)
            return -1;
        slope->change_per_cycle =
            change == (uint64_t)INT64_MAX + 1 ? INT64_MIN : -(int64_t)change;
    }
    for (size_t i = 1; i < count; i++)
    {
        if (samples[i] > samples[i - 1])
            growing = 1;
        else if (samples[i] < samples[i - 1])
            noisy = 1;
    }
    slope->classification = !growing && !noisy ? BENCHMARK_RESOURCE_SLOPE_STABLE
                            : growing && !noisy
                                ? BENCHMARK_RESOURCE_SLOPE_GROWING
                                : BENCHMARK_RESOURCE_SLOPE_NOISY;
    return 0;
}

int benchmark_lifecycle_classify_resources(
    const benchmark_lifecycle_resources_t *samples, size_t count,
    benchmark_resource_slope_t *memory, benchmark_resource_slope_t *descriptors,
    benchmark_resource_slope_t *processes, benchmark_resource_slope_t *threads)
{
    uint64_t *values;

    if (samples == NULL || count < 2 || memory == NULL || descriptors == NULL ||
        processes == NULL || threads == NULL)
        return -1;
    if (count > SIZE_MAX / sizeof *values)
        return -1;
    values = malloc(count * sizeof *values);
    if (values == NULL)
        return -1;
    for (size_t i = 0; i < count; i++)
        values[i] = samples[i].peak_memory_bytes;
    if (benchmark_lifecycle_resource_slope(values, count, memory) != 0)
        goto fail;
    for (size_t i = 0; i < count; i++)
        values[i] = samples[i].descriptors;
    if (benchmark_lifecycle_resource_slope(values, count, descriptors) != 0)
        goto fail;
    for (size_t i = 0; i < count; i++)
        values[i] = samples[i].processes;
    if (benchmark_lifecycle_resource_slope(values, count, processes) != 0)
        goto fail;
    for (size_t i = 0; i < count; i++)
        values[i] = samples[i].threads;
    if (benchmark_lifecycle_resource_slope(values, count, threads) != 0)
        goto fail;
    free(values);
    return 0;

fail:
    free(values);
    return -1;
}
