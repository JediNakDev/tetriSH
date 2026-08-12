#ifndef TETRISH_BENCHMARK_PIPERUNNER_H
#define TETRISH_BENCHMARK_PIPERUNNER_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "benchmark.h"

typedef struct
{
    unsigned producer_threads;
    size_t queue_capacity;
    size_t statement_bytes;
    uint64_t child_service_time_ns;
    int child_available;
} benchmark_piperunner_profile_t;

typedef struct
{
    uint64_t user_cpu_ns;
    uint64_t system_cpu_ns;
    uint64_t resident_memory_bytes;
    uint64_t voluntary_context_switches;
    uint64_t involuntary_context_switches;
} benchmark_piperunner_resources_t;

typedef enum
{
    BENCHMARK_PIPERUNNER_ADMITTED,
    BENCHMARK_PIPERUNNER_REJECTED
} benchmark_piperunner_admission_t;

typedef enum
{
    BENCHMARK_PIPERUNNER_COMPLETED,
    BENCHMARK_PIPERUNNER_ERROR
} benchmark_piperunner_completion_t;

typedef struct
{
    benchmark_piperunner_profile_t profile;
    benchmark_outcomes_t outcomes;
    benchmark_piperunner_resources_t resources;
    uint64_t queue_high_water_mark;
    uint64_t occupancy_at_stop;
    uint64_t admission_cutoff;
    uint64_t work_drained;
    uint64_t shutdown_drain_duration_ns;
    int shutdown_started;
    benchmark_histogram_t admission_latency;
} benchmark_piperunner_result_t;

int benchmark_piperunner_profile_validate(
    const benchmark_piperunner_profile_t *profile);
void benchmark_piperunner_result_init(
    benchmark_piperunner_result_t *result,
    const benchmark_piperunner_profile_t *profile,
    benchmark_histogram_bin_t *admission_latency_storage,
    size_t admission_latency_capacity);
int benchmark_piperunner_record_admission(
    benchmark_piperunner_result_t *result,
    benchmark_piperunner_admission_t admission, uint64_t latency_ns,
    uint64_t queue_occupancy);
int benchmark_piperunner_record_completion(
    benchmark_piperunner_result_t *result,
    benchmark_piperunner_completion_t completion);
int benchmark_piperunner_begin_shutdown(benchmark_piperunner_result_t *result,
                                        uint64_t queue_occupancy);
int benchmark_piperunner_finish_shutdown(benchmark_piperunner_result_t *result,
                                         uint64_t drain_duration_ns);
int benchmark_piperunner_result_validate(
    const benchmark_piperunner_result_t *result);
int benchmark_piperunner_write_json(FILE *output,
                                    const benchmark_piperunner_result_t *result,
                                    uint64_t duration_ns);

#endif
