#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lifecycle.h"
#include "test_output.h"

static int total;
static int failed;

static void check(int condition, const char *message)
{
    test_output_check(&total, &failed, message, condition);
}

typedef struct
{
    benchmark_lifecycle_action_result_t result;
    unsigned calls;
} action_context_t;

static benchmark_lifecycle_action_result_t action(void *context)
{
    action_context_t *state = context;
    state->calls++;
    return state->result;
}

static void test_operation_names(void)
{
    check(strcmp(benchmark_lifecycle_operation_name(
                     BENCHMARK_LIFECYCLE_SHELL_SPAWN_AND_COMPLETION),
                 "shell_spawn_and_completion") == 0,
          "shell spawn and completion has a stable result name");
    check(strcmp(benchmark_lifecycle_operation_name(
                     BENCHMARK_LIFECYCLE_CONTROL_STATUS_LOADED),
                 "control_status_loaded") == 0,
          "loaded control status is separate from idle status");
    check(strcmp(benchmark_lifecycle_operation_name(
                     BENCHMARK_LIFECYCLE_LOGGER_RESTART_READINESS),
                 "logger_restart_readiness") == 0,
          "logger restart readiness has a stable result name");
    check(strcmp(benchmark_lifecycle_operation_name(
                     BENCHMARK_LIFECYCLE_DATABASE_RECOVERY_FIRST_SUCCESS),
                 "database_recovery_first_success") == 0,
          "database recovery ends at the first successful operation");
    check(benchmark_lifecycle_operation_name(
              (benchmark_lifecycle_operation_t)-1) == NULL,
          "invalid lifecycle operation is rejected");
}

static void test_measurement_outcomes(void)
{
    benchmark_histogram_bin_t bins[8];
    benchmark_histogram_t histogram;
    benchmark_outcomes_t outcomes = {0};
    action_context_t context = {.result = BENCHMARK_LIFECYCLE_ACTION_SUCCESS};

    benchmark_histogram_init(&histogram, bins, 8);
    check(benchmark_lifecycle_measure(&histogram, &outcomes, action,
                                      &context) == 0,
          "successful lifecycle action is measured");
    context.result = BENCHMARK_LIFECYCLE_ACTION_TIMED_OUT;
    check(benchmark_lifecycle_measure(&histogram, &outcomes, action,
                                      &context) == 0,
          "timed out lifecycle action is measured");
    context.result = BENCHMARK_LIFECYCLE_ACTION_DISCONNECTED;
    check(benchmark_lifecycle_measure(&histogram, &outcomes, action,
                                      &context) == 0,
          "disconnected lifecycle action is measured");
    check(context.calls == 3 && histogram.count == 3,
          "every lifecycle action contributes a latency sample");
    check(outcomes.attempted == 3 && outcomes.admitted == 3 &&
              outcomes.completed == 1 && outcomes.timed_out == 1 &&
              outcomes.disconnected == 1,
          "lifecycle outcomes reconcile exactly");
    check(benchmark_outcomes_reconcile(&outcomes) == 0,
          "measured lifecycle outcomes remain auditable");
    check(benchmark_lifecycle_measure(NULL, &outcomes, action, &context) == -1,
          "invalid lifecycle measurement input is rejected");
    context.result = (benchmark_lifecycle_action_result_t)99;
    check(benchmark_lifecycle_measure(&histogram, &outcomes, action,
                                      &context) == -1 &&
              histogram.count == 3,
          "invalid lifecycle action result cannot corrupt measurements");
}

static void test_recovery_is_two_measurements(void)
{
    check(BENCHMARK_LIFECYCLE_LOGGER_RESTART_READINESS !=
                  BENCHMARK_LIFECYCLE_LOGGER_RECOVERY_FIRST_SUCCESS &&
              BENCHMARK_LIFECYCLE_DATABASE_RESTART_READINESS !=
                  BENCHMARK_LIFECYCLE_DATABASE_RECOVERY_FIRST_SUCCESS,
          "restart readiness and public recovery success are distinct metrics");
}

static void test_resource_slopes(void)
{
    const uint64_t stable[] = {7, 7, 7};
    const uint64_t growing[] = {10, 12, 16};
    const uint64_t noisy[] = {10, 13, 11};
    benchmark_resource_slope_t slope;
    const benchmark_lifecycle_resources_t samples[] = {
        {.peak_memory_bytes = 100,
         .descriptors = 4,
         .processes = 3,
         .threads = 8},
        {.peak_memory_bytes = 104,
         .descriptors = 4,
         .processes = 3,
         .threads = 9},
        {.peak_memory_bytes = 108,
         .descriptors = 4,
         .processes = 3,
         .threads = 10},
    };
    benchmark_resource_slope_t memory;
    benchmark_resource_slope_t descriptors;
    benchmark_resource_slope_t processes;
    benchmark_resource_slope_t threads;

    check(benchmark_lifecycle_resource_slope(stable, 3, &slope) == 0 &&
              slope.classification == BENCHMARK_RESOURCE_SLOPE_STABLE,
          "unchanged resource use is stable");
    check(benchmark_lifecycle_resource_slope(growing, 3, &slope) == 0 &&
              slope.classification == BENCHMARK_RESOURCE_SLOPE_GROWING &&
              slope.change_per_cycle == 3,
          "monotonic growth reports a per-cycle slope");
    check(benchmark_lifecycle_resource_slope(noisy, 3, &slope) == 0 &&
              slope.classification == BENCHMARK_RESOURCE_SLOPE_NOISY,
          "non-monotonic resource use is noisy, not a host threshold failure");
    check(benchmark_lifecycle_classify_resources(
              samples, 3, &memory, &descriptors, &processes, &threads) == 0 &&
              memory.classification == BENCHMARK_RESOURCE_SLOPE_GROWING &&
              descriptors.classification == BENCHMARK_RESOURCE_SLOPE_STABLE &&
              processes.classification == BENCHMARK_RESOURCE_SLOPE_STABLE &&
              threads.classification == BENCHMARK_RESOURCE_SLOPE_GROWING,
          "resource slope reports memory descriptors processes and threads");
    check(benchmark_lifecycle_resource_slope(stable, 1, &slope) == -1,
          "one resource sample cannot establish a slope");
    const uint64_t overflowing[] = {0, UINT64_MAX};
    check(benchmark_lifecycle_resource_slope(overflowing, 2, &slope) == -1,
          "resource slope rejects values outside its signed result range");
}

int main(void)
{
    test_output_begin("lifecycle benchmark");
    test_operation_names();
    test_measurement_outcomes();
    test_recovery_is_two_measurements();
    test_resource_slopes();
    test_output_summary(total, failed, 0);
    return failed == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
