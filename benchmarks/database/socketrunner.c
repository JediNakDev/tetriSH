#include "socketrunner.h"

#include <string.h>

static const char *payload_name(benchmark_socketrunner_payload_t payload)
{
    switch (payload)
    {
    case BENCHMARK_SOCKETRUNNER_PAYLOAD_CONTROL:
        return "control";
    case BENCHMARK_SOCKETRUNNER_PAYLOAD_AUTHENTICATION:
        return "authentication";
    case BENCHMARK_SOCKETRUNNER_PAYLOAD_MAXIMUM:
        return "maximum";
    }
    return NULL;
}

static const char *statement_name(benchmark_socketrunner_statement_t statement)
{
    switch (statement)
    {
    case BENCHMARK_SOCKETRUNNER_STATEMENT_SUCCESS:
        return "successful";
    case BENCHMARK_SOCKETRUNNER_STATEMENT_REJECTED:
        return "rejected";
    case BENCHMARK_SOCKETRUNNER_STATEMENT_REGISTRATION:
        return "registration";
    case BENCHMARK_SOCKETRUNNER_STATEMENT_HISTORY:
        return "history";
    }
    return NULL;
}

static int supported_concurrency(unsigned clients, unsigned maximum)
{
    return clients == maximum || clients == 1 || clients == 2 || clients == 4 ||
           clients == 8 || clients == 16 || clients == 32;
}

int benchmark_socketrunner_profile_validate(
    const benchmark_socketrunner_profile_t *profile)
{
    unsigned valid_phases = (1U << BENCHMARK_SOCKETRUNNER_LATENCY_COUNT) - 1;

    if (profile == NULL || profile->configured_max_clients == 0 ||
        profile->concurrent_clients == 0 ||
        profile->concurrent_clients > profile->configured_max_clients ||
        !supported_concurrency(profile->concurrent_clients,
                               profile->configured_max_clients) ||
        profile->payload_bytes == 0 || payload_name(profile->payload) == NULL ||
        statement_name(profile->statement) == NULL ||
        (profile->connection_reuse != 0 && profile->connection_reuse != 1) ||
        (profile->observable_phases & ~valid_phases) != 0 ||
        (profile->observable_phases &
         BENCHMARK_SOCKETRUNNER_TOTAL_OBSERVABLE) == 0)
        return -1;
    return 0;
}

void benchmark_socketrunner_result_init(
    benchmark_socketrunner_result_t *result,
    const benchmark_socketrunner_profile_t *profile,
    benchmark_histogram_bin_t *latency_storage, size_t latency_capacity)
{
    memset(result, 0, sizeof *result);
    result->profile = *profile;
    for (size_t i = 0; i < BENCHMARK_SOCKETRUNNER_LATENCY_COUNT; i++)
        benchmark_histogram_init(&result->latency[i],
                                 latency_storage + i * latency_capacity,
                                 latency_capacity);
}

static uint64_t timing_value(const benchmark_socketrunner_timing_t *timing,
                             benchmark_socketrunner_latency_phase_t phase)
{
    switch (phase)
    {
    case BENCHMARK_SOCKETRUNNER_CONNECT_LATENCY:
        return timing->connect_ns;
    case BENCHMARK_SOCKETRUNNER_READINESS_LATENCY:
        return timing->readiness_ns;
    case BENCHMARK_SOCKETRUNNER_REQUEST_WRITE_LATENCY:
        return timing->request_write_ns;
    case BENCHMARK_SOCKETRUNNER_RESPONSE_WAIT_READ_LATENCY:
        return timing->response_wait_read_ns;
    case BENCHMARK_SOCKETRUNNER_TOTAL_LATENCY:
        return timing->total_ns;
    case BENCHMARK_SOCKETRUNNER_LATENCY_COUNT:
        break;
    }
    return 0;
}

static int histogram_can_record(const benchmark_histogram_t *histogram,
                                uint64_t value)
{
    for (size_t i = 0; i < histogram->used; i++)
        if (histogram->bins[i].value_ns == value)
            return 1;
    return histogram->used < histogram->capacity;
}

int benchmark_socketrunner_record_response(
    benchmark_socketrunner_result_t *result, db_status_t status,
    const benchmark_socketrunner_timing_t *timing, int committed)
{
    if (result == NULL || timing == NULL ||
        benchmark_socketrunner_profile_validate(&result->profile) != 0 ||
        status < DB_OK || status > DB_IO ||
        (committed != 0 && committed != 1) || (committed && status != DB_OK))
        return -1;
    for (size_t i = 0; i < BENCHMARK_SOCKETRUNNER_LATENCY_COUNT; i++)
        if ((result->profile.observable_phases &
             BENCHMARK_SOCKETRUNNER_PHASE(i)) != 0 &&
            !histogram_can_record(&result->latency[i], timing_value(timing, i)))
            return -1;
    for (size_t i = 0; i < BENCHMARK_SOCKETRUNNER_LATENCY_COUNT; i++)
        if ((result->profile.observable_phases &
             BENCHMARK_SOCKETRUNNER_PHASE(i)) != 0 &&
            benchmark_histogram_record(&result->latency[i],
                                       timing_value(timing, i)) != 0)
            return -1;
    result->outcomes.attempted++;
    result->outcomes.admitted++;
    switch (status)
    {
    case DB_OK:
        result->outcomes.completed++;
        result->successful_commits += committed;
        break;
    case DB_RETRY:
        result->outcomes.failed++;
        result->retries++;
        break;
    case DB_ERROR:
        result->outcomes.failed++;
        result->rejections++;
        break;
    case DB_TIMEOUT:
        result->outcomes.timed_out++;
        break;
    case DB_IO:
        result->outcomes.disconnected++;
        break;
    }
    return 0;
}

int benchmark_socketrunner_result_validate(
    const benchmark_socketrunner_result_t *result)
{
    if (result == NULL ||
        benchmark_socketrunner_profile_validate(&result->profile) != 0 ||
        result->latency[BENCHMARK_SOCKETRUNNER_TOTAL_LATENCY].count !=
            result->outcomes.attempted ||
        result->successful_commits > result->outcomes.completed ||
        result->retries > result->outcomes.failed ||
        result->rejections > result->outcomes.failed ||
        result->rejections > result->outcomes.failed - result->retries ||
        benchmark_outcomes_reconcile(&result->outcomes) != 0)
        return -1;
    for (size_t i = 0; i < BENCHMARK_SOCKETRUNNER_LATENCY_COUNT; i++)
    {
        uint64_t expected = (result->profile.observable_phases &
                             BENCHMARK_SOCKETRUNNER_PHASE(i))
                                ? result->outcomes.attempted
                                : 0;

        if (result->latency[i].count != expected)
            return -1;
    }
    return 0;
}

static int write_latency(FILE *output, const benchmark_histogram_t *histogram,
                         int observable)
{
    benchmark_latency_summary_t summary;

    if (!observable)
        return fputs("{\"observable\":false,\"folded_into_total\":true}",
                     output) == EOF
                   ? -1
                   : 0;
    if (benchmark_histogram_summarize(histogram, &summary) != 0)
        return -1;
    return fprintf(output,
                   "{\"observable\":true,\"count\":%llu,\"minimum\":%llu,"
                   "\"p50\":%llu,\"p95\":%llu,\"p99\":%llu,"
                   "\"p99.9\":%llu,\"maximum\":%llu}",
                   (unsigned long long)summary.count,
                   (unsigned long long)summary.minimum_ns,
                   (unsigned long long)summary.p50_ns,
                   (unsigned long long)summary.p95_ns,
                   (unsigned long long)summary.p99_ns,
                   (unsigned long long)summary.p999_ns,
                   (unsigned long long)summary.maximum_ns) < 0
               ? -1
               : 0;
}

int benchmark_socketrunner_write_json(
    FILE *output, const benchmark_socketrunner_result_t *result,
    uint64_t duration_ns)
{
    const benchmark_socketrunner_profile_t *profile;
    const benchmark_outcomes_t *outcomes;
    const benchmark_socketrunner_resources_t *resources;

    if (output == NULL || duration_ns == 0 ||
        benchmark_socketrunner_result_validate(result) != 0)
        return -1;
    profile = &result->profile;
    outcomes = &result->outcomes;
    resources = &result->resources;
    if (fprintf(output,
                "{\"schema_version\":\"%s\",\"benchmark\":\"socketrunner\","
                "\"duration_ns\":%llu,\"configuration\":{"
                "\"concurrent_clients\":%u,\"configured_max_clients\":%u,"
                "\"payload\":\"%s\",\"payload_bytes\":%llu,"
                "\"statement\":\"%s\",\"connection_reuse\":%s},"
                "\"ownership_contract\":\"shared Unix stream service; "
                "not equivalent to PipeRunner private-child ownership\","
                "\"outcomes\":{\"attempted\":%llu,\"admitted\":%llu,"
                "\"completed\":%llu,\"failed\":%llu,\"timed_out\":%llu,"
                "\"disconnected\":%llu,\"dropped\":%llu,\"pending\":%llu,"
                "\"throughput_per_second\":%.17g},"
                "\"contention\":{\"successful_commits\":%llu,"
                "\"retries\":%llu,\"rejections\":%llu},\"latency_ns\":{"
                "\"connect\":",
                BENCHMARK_SCHEMA_VERSION, (unsigned long long)duration_ns,
                profile->concurrent_clients, profile->configured_max_clients,
                payload_name(profile->payload),
                (unsigned long long)profile->payload_bytes,
                statement_name(profile->statement),
                profile->connection_reuse ? "true" : "false",
                (unsigned long long)outcomes->attempted,
                (unsigned long long)outcomes->admitted,
                (unsigned long long)outcomes->completed,
                (unsigned long long)outcomes->failed,
                (unsigned long long)outcomes->timed_out,
                (unsigned long long)outcomes->disconnected,
                (unsigned long long)outcomes->dropped,
                (unsigned long long)outcomes->pending,
                (double)outcomes->completed * 1000000000.0 / duration_ns,
                (unsigned long long)result->successful_commits,
                (unsigned long long)result->retries,
                (unsigned long long)result->rejections) < 0 ||
        write_latency(output,
                      &result->latency[BENCHMARK_SOCKETRUNNER_CONNECT_LATENCY],
                      profile->observable_phases &
                          BENCHMARK_SOCKETRUNNER_PHASE(
                              BENCHMARK_SOCKETRUNNER_CONNECT_LATENCY)) != 0 ||
        fputs(",\"readiness\":", output) == EOF ||
        write_latency(
            output, &result->latency[BENCHMARK_SOCKETRUNNER_READINESS_LATENCY],
            profile->observable_phases &
                BENCHMARK_SOCKETRUNNER_PHASE(
                    BENCHMARK_SOCKETRUNNER_READINESS_LATENCY)) != 0 ||
        fputs(",\"request_write\":", output) == EOF ||
        write_latency(
            output,
            &result->latency[BENCHMARK_SOCKETRUNNER_REQUEST_WRITE_LATENCY],
            profile->observable_phases &
                BENCHMARK_SOCKETRUNNER_PHASE(
                    BENCHMARK_SOCKETRUNNER_REQUEST_WRITE_LATENCY)) != 0 ||
        fputs(",\"response_wait_read\":", output) == EOF ||
        write_latency(
            output,
            &result->latency[BENCHMARK_SOCKETRUNNER_RESPONSE_WAIT_READ_LATENCY],
            profile->observable_phases &
                BENCHMARK_SOCKETRUNNER_PHASE(
                    BENCHMARK_SOCKETRUNNER_RESPONSE_WAIT_READ_LATENCY)) != 0 ||
        fputs(",\"total\":", output) == EOF ||
        write_latency(output,
                      &result->latency[BENCHMARK_SOCKETRUNNER_TOTAL_LATENCY],
                      1) != 0 ||
        fprintf(output,
                "},\"resources\":{\"user_cpu_ns\":%llu,"
                "\"system_cpu_ns\":%llu,\"resident_memory_bytes\":%llu,"
                "\"voluntary_context_switches\":%llu,"
                "\"involuntary_context_switches\":%llu}}\n",
                (unsigned long long)resources->user_cpu_ns,
                (unsigned long long)resources->system_cpu_ns,
                (unsigned long long)resources->resident_memory_bytes,
                (unsigned long long)resources->voluntary_context_switches,
                (unsigned long long)resources->involuntary_context_switches) <
            0)
        return -1;
    return ferror(output) ? -1 : 0;
}
