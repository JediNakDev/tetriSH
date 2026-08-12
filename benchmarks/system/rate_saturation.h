#ifndef TETRISH_SYSTEM_RATE_SATURATION_H
#define TETRISH_SYSTEM_RATE_SATURATION_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "benchmark.h"

typedef enum
{
    BENCHMARK_SYSTEM_SAMPLE_COMPLETED,
    BENCHMARK_SYSTEM_SAMPLE_FAILED,
    BENCHMARK_SYSTEM_SAMPLE_TIMED_OUT,
} benchmark_system_sample_status_t;

typedef struct
{
    uint64_t user_cpu_ns;
    uint64_t system_cpu_ns;
    uint64_t resident_memory_bytes;
    uint64_t descriptors;
    uint64_t processes;
    uint64_t threads;
} benchmark_system_resources_t;

typedef struct
{
    uint64_t elapsed_ns;
    uint64_t interval_ms;
    uint64_t state_frames;
    uint64_t longest_client_silence_ns;
    uint64_t shutdown_duration_ns;
    benchmark_outcomes_t outcomes;
    benchmark_latency_summary_t latency;
    benchmark_system_resources_t resources;
    benchmark_system_sample_status_t status;
} benchmark_system_rate_sample_t;

enum
{
    BENCHMARK_SYSTEM_KNEE_THROUGHPUT = 1 << 0,
    BENCHMARK_SYSTEM_KNEE_TAIL_LATENCY = 1 << 1,
    BENCHMARK_SYSTEM_KNEE_DROPS = 1 << 2,
    BENCHMARK_SYSTEM_KNEE_DISCONNECTS = 1 << 3,
};

typedef struct
{
    int found;
    size_t sample_index;
    unsigned evidence;
} benchmark_system_rate_knee_t;

int benchmark_system_rate_sample_validate(
    const benchmark_system_rate_sample_t *sample);
int benchmark_system_rate_find_knee(
    const benchmark_system_rate_sample_t *samples, size_t count,
    benchmark_system_rate_knee_t *knee);
int benchmark_system_rate_write_json(
    FILE *output, const benchmark_system_rate_sample_t *sweep,
    size_t sweep_count, const benchmark_system_rate_knee_t *knee,
    const benchmark_system_rate_sample_t *minutes, size_t minute_count);

#endif
