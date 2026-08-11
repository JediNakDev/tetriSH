#include "auth_metrics.h"

#include <string.h>

const char *benchmark_auth_operation_name(benchmark_auth_operation_t operation)
{
    static const char *const names[] = {
        "secure_handshake",
        "guest_entry",
        "existing_account_login",
        "registration",
        "jwt_mint",
        "jwt_verify",
        "invalid_credential",
        "expired_token",
        "malformed_token",
        "database_unavailable_fallback",
    };

    return operation >= BENCHMARK_AUTH_SECURE_HANDSHAKE &&
                   operation <= BENCHMARK_AUTH_DATABASE_UNAVAILABLE_FALLBACK
               ? names[operation]
               : NULL;
}

const char *benchmark_auth_workload_name(benchmark_auth_workload_t workload)
{
    static const char *const names[] = {"valid", "invalid", "fallback"};

    return workload >= BENCHMARK_AUTH_VALID_WORKLOAD &&
                   workload <= BENCHMARK_AUTH_FALLBACK_WORKLOAD
               ? names[workload]
               : NULL;
}

int benchmark_auth_profile_validate(const benchmark_auth_profile_t *profile)
{
    if (profile == NULL ||
        benchmark_auth_operation_name(profile->operation) == NULL ||
        benchmark_auth_workload_name(profile->workload) == NULL ||
        profile->pbkdf2_iterations == 0 || profile->jwt_ttl_seconds == 0 ||
        profile->jwt_algorithm == NULL ||
        strcmp(profile->jwt_algorithm, "HS256") != 0)
        return -1;
    return profile->clients == 1 || profile->clients == 16 ||
                   profile->clients == 64 || profile->clients == 128 ||
                   profile->clients == 254
               ? 0
               : -1;
}

static int phase_valid(const benchmark_latency_summary_t *phase,
                       uint64_t attempted)
{
    return phase->count <= attempted;
}

int benchmark_auth_result_validate(const benchmark_auth_profile_t *profile,
                                   const benchmark_auth_result_t *result)
{
    const benchmark_auth_outcomes_t *outcomes;

    if (benchmark_auth_profile_validate(profile) != 0 || result == NULL)
        return -1;
    outcomes = &result->outcomes;
    if (outcomes->attempted == 0 ||
        result->operation_latency.count != outcomes->attempted ||
        outcomes->succeeded > outcomes->attempted ||
        outcomes->rejected > outcomes->attempted - outcomes->succeeded ||
        outcomes->timed_out >
            outcomes->attempted - outcomes->succeeded - outcomes->rejected ||
        outcomes->fell_back != outcomes->attempted - outcomes->succeeded -
                                   outcomes->rejected - outcomes->timed_out ||
        result->maximum_incomplete_sessions > profile->clients ||
        !phase_valid(&result->security_phase_latency, outcomes->attempted) ||
        !phase_valid(&result->password_hash_phase_latency,
                     outcomes->attempted) ||
        !phase_valid(&result->database_phase_latency, outcomes->attempted) ||
        !phase_valid(&result->token_phase_latency, outcomes->attempted))
        return -1;
    return 0;
}

static int write_latency(FILE *output,
                         const benchmark_latency_summary_t *latency)
{
    if (latency->count == 0)
        return fputs("{\"count\":0,\"p50_ns\":null,\"p99_ns\":null}", output) ==
                       EOF
                   ? -1
                   : 0;
    return fprintf(output, "{\"count\":%llu,\"p50_ns\":%llu,\"p99_ns\":%llu}",
                   (unsigned long long)latency->count,
                   (unsigned long long)latency->p50_ns,
                   (unsigned long long)latency->p99_ns) < 0
               ? -1
               : 0;
}

int benchmark_auth_write_json(FILE *output,
                              const benchmark_auth_profile_t *profile,
                              const benchmark_auth_result_t *result)
{
    const benchmark_auth_outcomes_t *outcomes;

    if (output == NULL || benchmark_auth_result_validate(profile, result) != 0)
        return -1;
    outcomes = &result->outcomes;
    if (fprintf(output,
                "{\"schema_version\":\"%s\",\"benchmark\":\"auth\","
                "\"operation\":\"%s\",\"workload\":\"%s\","
                "\"clients\":%u,\"cold_setup_duration_ns\":%llu,"
                "\"cryptography\":{\"pbkdf2_iterations\":%u,"
                "\"jwt_ttl_seconds\":%u,\"jwt_algorithm\":\"%s\"},"
                "\"outcomes\":{\"attempted\":%llu,\"succeeded\":%llu,"
                "\"rejected\":%llu,\"timed_out\":%llu,\"fell_back\":%llu},"
                "\"rates\":{\"completion_fraction\":%.17g,"
                "\"timeout_fraction\":%.17g},"
                "\"latency_ns\":{\"operation\":",
                BENCHMARK_SCHEMA_VERSION,
                benchmark_auth_operation_name(profile->operation),
                benchmark_auth_workload_name(profile->workload),
                profile->clients,
                (unsigned long long)result->cold_setup_duration_ns,
                profile->pbkdf2_iterations, profile->jwt_ttl_seconds,
                profile->jwt_algorithm, (unsigned long long)outcomes->attempted,
                (unsigned long long)outcomes->succeeded,
                (unsigned long long)outcomes->rejected,
                (unsigned long long)outcomes->timed_out,
                (unsigned long long)outcomes->fell_back,
                (double)outcomes->succeeded / outcomes->attempted,
                (double)outcomes->timed_out / outcomes->attempted) < 0 ||
        write_latency(output, &result->operation_latency) != 0 ||
        fputs(",\"security_phase\":", output) == EOF ||
        write_latency(output, &result->security_phase_latency) != 0 ||
        fputs(",\"password_hash_phase\":", output) == EOF ||
        write_latency(output, &result->password_hash_phase_latency) != 0 ||
        fputs(",\"database_phase\":", output) == EOF ||
        write_latency(output, &result->database_phase_latency) != 0 ||
        fputs(",\"token_phase\":", output) == EOF ||
        write_latency(output, &result->token_phase_latency) != 0)
        return -1;
    return fprintf(output,
                   "},\"database_retries\":%llu,"
                   "\"maximum_incomplete_sessions\":%llu,\"resources\":{"
                   "\"user_cpu_ns\":%llu,\"system_cpu_ns\":%llu,"
                   "\"peak_memory_bytes\":%llu}}\n",
                   (unsigned long long)result->database_retries,
                   (unsigned long long)result->maximum_incomplete_sessions,
                   (unsigned long long)result->resources.user_cpu_ns,
                   (unsigned long long)result->resources.system_cpu_ns,
                   (unsigned long long)result->resources.peak_memory_bytes) <
                       0 ||
                   ferror(output)
               ? -1
               : 0;
}
