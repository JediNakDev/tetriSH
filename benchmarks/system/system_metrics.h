#ifndef TETRISH_SYSTEM_METRICS_H
#define TETRISH_SYSTEM_METRICS_H

#include <stdint.h>
#include <stdio.h>

#include "benchmark.h"

#define SYSTEM_BENCHMARK_REFERENCE_CLIENTS 254U
#define SYSTEM_BENCHMARK_REFERENCE_INTERVAL_MS 100U
#define SYSTEM_BENCHMARK_REFERENCE_OFFERED_PER_SECOND 2540U

typedef enum
{
    SYSTEM_LAYOUT_ONE_ROOM,
    SYSTEM_LAYOUT_ONE_PLAYER_PER_ROOM,
    SYSTEM_LAYOUT_UNEVEN_TWENTY_ROOMS,
} system_benchmark_layout_t;

typedef struct
{
    uint64_t offered_commands;
    uint64_t successful_sends;
    uint64_t state_frames;
    uint64_t longest_silence_ns;
    uint64_t disconnects;
} system_benchmark_client_metrics_t;

typedef struct
{
    uint64_t cpu_user_ns;
    uint64_t cpu_system_ns;
    uint64_t peak_memory_bytes;
    uint64_t descriptors;
    uint64_t processes;
    uint64_t threads;
    uint64_t voluntary_context_switches;
    uint64_t involuntary_context_switches;
    uint64_t shutdown_duration_ns;
} system_benchmark_resources_t;

typedef struct
{
    unsigned clients;
    system_benchmark_layout_t layout;
    unsigned command_interval_ms;
    uint64_t duration_ns;
    system_benchmark_client_metrics_t *per_client;
    system_benchmark_resources_t resources;
} system_benchmark_result_t;

const char *system_benchmark_layout_name(system_benchmark_layout_t layout);
int system_benchmark_room_for_client(system_benchmark_layout_t layout,
                                     unsigned client);
int system_benchmark_reconcile(const system_benchmark_result_t *result,
                               benchmark_outcomes_t *outcomes);
int system_benchmark_write_configuration(
    FILE *output, const system_benchmark_result_t *result);

#endif
