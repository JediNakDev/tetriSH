#ifndef TETRISH_BENCHMARK_SOCKETRUNNER_H
#define TETRISH_BENCHMARK_SOCKETRUNNER_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "benchmark.h"
#include "libtetrisdb/status.h"

typedef enum
{
    BENCHMARK_SOCKETRUNNER_PAYLOAD_CONTROL,
    BENCHMARK_SOCKETRUNNER_PAYLOAD_AUTHENTICATION,
    BENCHMARK_SOCKETRUNNER_PAYLOAD_MAXIMUM,
} benchmark_socketrunner_payload_t;

typedef enum
{
    BENCHMARK_SOCKETRUNNER_STATEMENT_SUCCESS,
    BENCHMARK_SOCKETRUNNER_STATEMENT_REJECTED,
    BENCHMARK_SOCKETRUNNER_STATEMENT_REGISTRATION,
    BENCHMARK_SOCKETRUNNER_STATEMENT_HISTORY,
} benchmark_socketrunner_statement_t;

typedef enum
{
    BENCHMARK_SOCKETRUNNER_CONNECT_LATENCY,
    BENCHMARK_SOCKETRUNNER_READINESS_LATENCY,
    BENCHMARK_SOCKETRUNNER_REQUEST_WRITE_LATENCY,
    BENCHMARK_SOCKETRUNNER_RESPONSE_WAIT_READ_LATENCY,
    BENCHMARK_SOCKETRUNNER_TOTAL_LATENCY,
    BENCHMARK_SOCKETRUNNER_LATENCY_COUNT,
} benchmark_socketrunner_latency_phase_t;

#define BENCHMARK_SOCKETRUNNER_PHASE(phase) (1U << (phase))
#define BENCHMARK_SOCKETRUNNER_TOTAL_OBSERVABLE                                \
    BENCHMARK_SOCKETRUNNER_PHASE(BENCHMARK_SOCKETRUNNER_TOTAL_LATENCY)

typedef struct
{
    unsigned concurrent_clients;
    unsigned configured_max_clients;
    size_t payload_bytes;
    benchmark_socketrunner_payload_t payload;
    benchmark_socketrunner_statement_t statement;
    int connection_reuse;
    unsigned observable_phases;
} benchmark_socketrunner_profile_t;

typedef struct
{
    uint64_t user_cpu_ns;
    uint64_t system_cpu_ns;
    uint64_t resident_memory_bytes;
    uint64_t voluntary_context_switches;
    uint64_t involuntary_context_switches;
} benchmark_socketrunner_resources_t;

typedef struct
{
    uint64_t connect_ns;
    uint64_t readiness_ns;
    uint64_t request_write_ns;
    uint64_t response_wait_read_ns;
    uint64_t total_ns;
} benchmark_socketrunner_timing_t;

typedef struct
{
    benchmark_socketrunner_profile_t profile;
    benchmark_outcomes_t outcomes;
    benchmark_socketrunner_resources_t resources;
    uint64_t retries;
    uint64_t successful_commits;
    uint64_t rejections;
    benchmark_histogram_t latency[BENCHMARK_SOCKETRUNNER_LATENCY_COUNT];
} benchmark_socketrunner_result_t;

int benchmark_socketrunner_profile_validate(
    const benchmark_socketrunner_profile_t *profile);
void benchmark_socketrunner_result_init(
    benchmark_socketrunner_result_t *result,
    const benchmark_socketrunner_profile_t *profile,
    benchmark_histogram_bin_t *latency_storage, size_t latency_capacity);
int benchmark_socketrunner_record_response(
    benchmark_socketrunner_result_t *result, db_status_t status,
    const benchmark_socketrunner_timing_t *timing, int committed);
int benchmark_socketrunner_result_validate(
    const benchmark_socketrunner_result_t *result);
int benchmark_socketrunner_write_json(
    FILE *output, const benchmark_socketrunner_result_t *result,
    uint64_t duration_ns);

#endif
