#ifndef TETRISH_BENCHMARK_BATTLE_ROYALE_H
#define TETRISH_BENCHMARK_BATTLE_ROYALE_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "benchmark.h"

typedef enum
{
    BENCHMARK_BATTLE_ROYALE_IDLE_TARGETS,
    BENCHMARK_BATTLE_ROYALE_TICKING_TARGETS,
    BENCHMARK_BATTLE_ROYALE_SIMULTANEOUS_TARGETS,
} benchmark_battle_royale_target_mode_t;

typedef enum
{
    BENCHMARK_BATTLE_ROYALE_ADMITTED,
    BENCHMARK_BATTLE_ROYALE_DROPPED,
} benchmark_battle_royale_admission_t;

typedef enum
{
    BENCHMARK_BATTLE_ROYALE_APPLIED,
    BENCHMARK_BATTLE_ROYALE_FAILED,
    BENCHMARK_BATTLE_ROYALE_DUPLICATE,
} benchmark_battle_royale_observation_t;

typedef struct
{
    unsigned active_rooms;
    unsigned supported_max_rooms;
    unsigned concurrent_attackers;
    unsigned burst_size;
    unsigned deterministic_seed;
    benchmark_battle_royale_target_mode_t target_mode;
} benchmark_battle_royale_profile_t;

typedef struct
{
    uint64_t user_cpu_ns;
    uint64_t system_cpu_ns;
    uint64_t resident_memory_bytes;
    uint64_t voluntary_context_switches;
    uint64_t involuntary_context_switches;
    uint64_t ipc_queue_high_water_mark;
} benchmark_battle_royale_resources_t;

typedef struct
{
    benchmark_battle_royale_profile_t profile;
    benchmark_outcomes_t outcomes;
    benchmark_battle_royale_resources_t resources;
    uint64_t delivered;
    uint64_t duplicated;
    uint64_t target_ticks;
    uint64_t longest_target_tick_silence_ns;
    uint64_t drain_duration_ns;
    benchmark_histogram_t emission_to_next_target_garbage_observation_latency;
    benchmark_histogram_t ordinary_command_latency;
} benchmark_battle_royale_result_t;

int benchmark_battle_royale_profile_validate(
    const benchmark_battle_royale_profile_t *profile);
void benchmark_battle_royale_result_init(
    benchmark_battle_royale_result_t *result,
    const benchmark_battle_royale_profile_t *profile,
    benchmark_histogram_bin_t *latency_storage, size_t latency_capacity);
int benchmark_battle_royale_record_offer(
    benchmark_battle_royale_result_t *result,
    benchmark_battle_royale_admission_t admission,
    uint64_t ipc_queue_occupancy);
int benchmark_battle_royale_record_observation(
    benchmark_battle_royale_result_t *result,
    benchmark_battle_royale_observation_t observation, uint64_t latency_ns);
int benchmark_battle_royale_record_target_tick(
    benchmark_battle_royale_result_t *result, uint64_t silence_ns);
int benchmark_battle_royale_record_ordinary_command(
    benchmark_battle_royale_result_t *result, uint64_t latency_ns);
int benchmark_battle_royale_result_validate(
    const benchmark_battle_royale_result_t *result);
int benchmark_battle_royale_write_json(
    FILE *output, const benchmark_battle_royale_result_t *result,
    uint64_t duration_ns);

#endif
