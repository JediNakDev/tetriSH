#ifndef TETRISH_AUTH_BENCHMARK_METRICS_H
#define TETRISH_AUTH_BENCHMARK_METRICS_H

#include <stdint.h>
#include <stdio.h>

#include "benchmark.h"

typedef enum
{
    BENCHMARK_AUTH_SECURE_HANDSHAKE,
    BENCHMARK_AUTH_GUEST_ENTRY,
    BENCHMARK_AUTH_EXISTING_ACCOUNT_LOGIN,
    BENCHMARK_AUTH_REGISTRATION,
    BENCHMARK_AUTH_JWT_MINT,
    BENCHMARK_AUTH_JWT_VERIFY,
    BENCHMARK_AUTH_INVALID_CREDENTIAL,
    BENCHMARK_AUTH_EXPIRED_TOKEN,
    BENCHMARK_AUTH_MALFORMED_TOKEN,
    BENCHMARK_AUTH_DATABASE_UNAVAILABLE_FALLBACK,
} benchmark_auth_operation_t;

typedef enum
{
    BENCHMARK_AUTH_VALID_WORKLOAD,
    BENCHMARK_AUTH_INVALID_WORKLOAD,
    BENCHMARK_AUTH_FALLBACK_WORKLOAD,
} benchmark_auth_workload_t;

typedef struct
{
    benchmark_auth_operation_t operation;
    benchmark_auth_workload_t workload;
    unsigned clients;
    unsigned pbkdf2_iterations;
    unsigned jwt_ttl_seconds;
    const char *jwt_algorithm;
} benchmark_auth_profile_t;

typedef struct
{
    uint64_t user_cpu_ns;
    uint64_t system_cpu_ns;
    uint64_t peak_memory_bytes;
} benchmark_auth_resources_t;

typedef struct
{
    uint64_t attempted;
    uint64_t succeeded;
    uint64_t rejected;
    uint64_t timed_out;
    uint64_t fell_back;
} benchmark_auth_outcomes_t;

typedef struct
{
    uint64_t cold_setup_duration_ns;
    benchmark_auth_outcomes_t outcomes;
    benchmark_latency_summary_t operation_latency;
    benchmark_latency_summary_t security_phase_latency;
    benchmark_latency_summary_t password_hash_phase_latency;
    benchmark_latency_summary_t database_phase_latency;
    benchmark_latency_summary_t token_phase_latency;
    benchmark_auth_resources_t resources;
    uint64_t database_retries;
    uint64_t maximum_incomplete_sessions;
} benchmark_auth_result_t;

const char *benchmark_auth_operation_name(benchmark_auth_operation_t operation);
const char *benchmark_auth_workload_name(benchmark_auth_workload_t workload);
int benchmark_auth_profile_validate(const benchmark_auth_profile_t *profile);
int benchmark_auth_result_validate(const benchmark_auth_profile_t *profile,
                                   const benchmark_auth_result_t *result);
int benchmark_auth_write_json(FILE *output,
                              const benchmark_auth_profile_t *profile,
                              const benchmark_auth_result_t *result);

#endif
