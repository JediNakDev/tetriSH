#ifndef TETRISH_TICK_FANOUT_BENCHMARK_H
#define TETRISH_TICK_FANOUT_BENCHMARK_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "benchmark.h"

typedef enum
{
    BENCHMARK_TICK_FANOUT_ONE_LARGE_ROOM,
    BENCHMARK_TICK_FANOUT_MANY_SMALL_ROOMS,
    BENCHMARK_TICK_FANOUT_UNEVEN_TWENTY_ROOMS,
} benchmark_tick_fanout_layout_t;

typedef struct
{
    unsigned clients;
    unsigned slow_readers;
    unsigned configured_tick_interval_ms;
    benchmark_tick_fanout_layout_t layout;
    int internal_jitter_observable;
} benchmark_tick_fanout_profile_t;

typedef struct
{
    uint64_t expected_observation_windows;
    uint64_t received_frames;
    uint64_t missed_observations;
    uint64_t coalesced_observations;
    uint64_t longest_silence_ns;
    benchmark_latency_summary_t cadence_error;
} benchmark_tick_fanout_client_t;

typedef struct
{
    uint64_t user_cpu_ns;
    uint64_t system_cpu_ns;
    uint64_t resident_memory_bytes;
    uint64_t descriptors;
    uint64_t voluntary_context_switches;
    uint64_t involuntary_context_switches;
} benchmark_tick_fanout_resources_t;

typedef struct
{
    benchmark_latency_summary_t internal_scheduled_jitter;
    uint64_t expected_ticks;
    uint64_t healthy_fanout_completions;
    uint64_t queue_high_water_mark;
    uint64_t disconnects;
    uint64_t drops;
    benchmark_tick_fanout_resources_t resources;
    const benchmark_tick_fanout_client_t *clients;
    size_t client_count;
} benchmark_tick_fanout_result_t;

const char *
benchmark_tick_fanout_layout_name(benchmark_tick_fanout_layout_t layout);
uint64_t benchmark_tick_fanout_cadence_error_ns(uint64_t observed_interval_ns,
                                                uint64_t expected_interval_ns);
int benchmark_tick_fanout_profile_validate(
    const benchmark_tick_fanout_profile_t *profile);
int benchmark_tick_fanout_result_validate(
    const benchmark_tick_fanout_profile_t *profile,
    const benchmark_tick_fanout_result_t *result);
int benchmark_tick_fanout_write_json(
    FILE *output, const benchmark_tick_fanout_profile_t *profile,
    const benchmark_tick_fanout_result_t *result);

#endif
