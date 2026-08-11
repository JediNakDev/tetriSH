#ifndef TETRISH_LOGGER_BENCHMARK_METRICS_H
#define TETRISH_LOGGER_BENCHMARK_METRICS_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "benchmark.h"

typedef enum
{
    BENCHMARK_LOGGER_PROFILE_PRODUCER_SCALING,
    BENCHMARK_LOGGER_PROFILE_RECORD_SIZE,
    BENCHMARK_LOGGER_PROFILE_NORMAL_SINK,
    BENCHMARK_LOGGER_PROFILE_SLOW_SINK,
    BENCHMARK_LOGGER_PROFILE_PAUSED_RECEIVER,
} benchmark_logger_profile_kind_t;

typedef struct
{
    const char *name;
    benchmark_logger_profile_kind_t kind;
    unsigned producers;
    size_t record_bytes;
} benchmark_logger_profile_t;

typedef struct
{
    uint64_t user_cpu_ns;
    uint64_t system_cpu_ns;
    uint64_t resident_memory_bytes;
    uint64_t voluntary_context_switches;
    uint64_t involuntary_context_switches;
} benchmark_logger_resources_t;

typedef struct
{
    uint64_t elapsed_ns;
    uint64_t attempted_datagrams;
    uint64_t accepted_sends;
    uint64_t written_records;
    uint64_t filtered_records;
    uint64_t channel_drops;
    uint64_t database_drops;
    uint64_t database_errors;
    uint64_t bytes;
    benchmark_latency_summary_t send_latency;
    benchmark_logger_resources_t resources;
} benchmark_logger_sample_t;

enum
{
    BENCHMARK_LOGGER_KNEE_WRITTEN_THROUGHPUT = 1 << 0,
    BENCHMARK_LOGGER_KNEE_SEND_LATENCY = 1 << 1,
    BENCHMARK_LOGGER_KNEE_CHANNEL_DROPS = 1 << 2,
};

typedef struct
{
    int found;
    size_t sample_index;
    unsigned evidence;
} benchmark_logger_knee_t;

const benchmark_logger_profile_t *benchmark_logger_profiles(size_t *count);
int benchmark_logger_profile_validate(
    const benchmark_logger_profile_t *profile);
int benchmark_logger_sample_validate(const benchmark_logger_sample_t *sample);
int benchmark_logger_find_knee(const benchmark_logger_sample_t *samples,
                               size_t count, benchmark_logger_knee_t *knee);
int benchmark_logger_write_json(FILE *output,
                                const benchmark_logger_profile_t *profile,
                                const benchmark_logger_sample_t *samples,
                                size_t count,
                                const benchmark_logger_knee_t *knee);

#endif
