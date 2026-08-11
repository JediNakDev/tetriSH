#include "piperunner.h"

#include <string.h>

int benchmark_piperunner_profile_validate(
    const benchmark_piperunner_profile_t *profile)
{
    if (profile == NULL || profile->producer_threads == 0 ||
        profile->queue_capacity == 0 || profile->statement_bytes == 0 ||
        profile->child_service_time_ns == 0 ||
        (profile->child_available != 0 && profile->child_available != 1))
        return -1;
    return 0;
}

void benchmark_piperunner_result_init(
    benchmark_piperunner_result_t *result,
    const benchmark_piperunner_profile_t *profile,
    benchmark_histogram_bin_t *admission_latency_storage,
    size_t admission_latency_capacity)
{
    memset(result, 0, sizeof *result);
    result->profile = *profile;
    benchmark_histogram_init(&result->admission_latency,
                             admission_latency_storage,
                             admission_latency_capacity);
}

int benchmark_piperunner_record_admission(
    benchmark_piperunner_result_t *result,
    benchmark_piperunner_admission_t admission, uint64_t latency_ns,
    uint64_t queue_occupancy)
{
    if (result == NULL ||
        benchmark_piperunner_profile_validate(&result->profile) != 0 ||
        result->shutdown_started || (int)admission < 0 ||
        admission > BENCHMARK_PIPERUNNER_REJECTED ||
        queue_occupancy > result->profile.queue_capacity)
        return -1;
    if (queue_occupancy > result->queue_high_water_mark)
        result->queue_high_water_mark = queue_occupancy;
    if (admission == BENCHMARK_PIPERUNNER_REJECTED)
    {
        result->outcomes.attempted++;
        result->outcomes.dropped++;
        return 0;
    }
    if (benchmark_histogram_record(&result->admission_latency, latency_ns) != 0)
        return -1;
    result->outcomes.attempted++;
    result->outcomes.admitted++;
    result->outcomes.pending++;
    return 0;
}

int benchmark_piperunner_record_completion(
    benchmark_piperunner_result_t *result,
    benchmark_piperunner_completion_t completion)
{
    if (result == NULL || result->outcomes.pending == 0 ||
        (int)completion < 0 || completion > BENCHMARK_PIPERUNNER_ERROR)
        return -1;
    result->outcomes.pending--;
    if (completion == BENCHMARK_PIPERUNNER_COMPLETED)
        result->outcomes.completed++;
    else
        result->outcomes.failed++;
    if (result->shutdown_started)
        result->work_drained++;
    return 0;
}

int benchmark_piperunner_begin_shutdown(benchmark_piperunner_result_t *result,
                                        uint64_t queue_occupancy)
{
    if (result == NULL || result->shutdown_started ||
        queue_occupancy > result->profile.queue_capacity)
        return -1;
    result->shutdown_started = 1;
    result->occupancy_at_stop = queue_occupancy;
    result->admission_cutoff = result->outcomes.attempted;
    return 0;
}

int benchmark_piperunner_finish_shutdown(benchmark_piperunner_result_t *result,
                                         uint64_t drain_duration_ns)
{
    if (result == NULL || !result->shutdown_started ||
        result->outcomes.pending != 0)
        return -1;
    result->shutdown_drain_duration_ns = drain_duration_ns;
    return benchmark_piperunner_result_validate(result);
}

int benchmark_piperunner_result_validate(
    const benchmark_piperunner_result_t *result)
{
    if (result == NULL ||
        benchmark_piperunner_profile_validate(&result->profile) != 0 ||
        result->queue_high_water_mark > result->profile.queue_capacity ||
        result->occupancy_at_stop > result->profile.queue_capacity ||
        result->admission_latency.count != result->outcomes.admitted ||
        benchmark_outcomes_reconcile(&result->outcomes) != 0)
        return -1;
    if (!result->shutdown_started)
        return 0;
    return result->admission_cutoff == result->outcomes.attempted &&
                   result->work_drained <= result->outcomes.admitted
               ? 0
               : -1;
}

static int write_latency(FILE *output, const benchmark_histogram_t *histogram)
{
    benchmark_latency_summary_t summary;

    if (histogram->count == 0)
        return fputs("{\"count\":0,\"minimum\":null,\"p50\":null,"
                     "\"p95\":null,\"p99\":null,\"p99.9\":null,"
                     "\"maximum\":null}",
                     output) == EOF
                   ? -1
                   : 0;
    if (benchmark_histogram_summarize(histogram, &summary) != 0)
        return -1;
    return fprintf(output,
                   "{\"count\":%llu,\"minimum\":%llu,\"p50\":%llu,"
                   "\"p95\":%llu,\"p99\":%llu,\"p99.9\":%llu,"
                   "\"maximum\":%llu}",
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

int benchmark_piperunner_write_json(FILE *output,
                                    const benchmark_piperunner_result_t *result,
                                    uint64_t duration_ns)
{
    const benchmark_piperunner_profile_t *profile;
    const benchmark_outcomes_t *outcomes;
    const benchmark_piperunner_resources_t *resources;

    if (output == NULL || duration_ns == 0 ||
        benchmark_piperunner_result_validate(result) != 0)
        return -1;
    profile = &result->profile;
    outcomes = &result->outcomes;
    resources = &result->resources;
    if (fprintf(output,
                "{\"schema_version\":\"%s\",\"benchmark\":\"piperunner\","
                "\"duration_ns\":%llu,\"configuration\":{"
                "\"producer_threads\":%u,\"queue_capacity\":%llu,"
                "\"statement_bytes\":%llu,\"child_service_time_ns\":%llu,"
                "\"child_available\":%s},\"admission\":{"
                "\"outcomes\":{\"attempted\":%llu,\"accepted\":%llu,"
                "\"dropped\":%llu},\"throughput_per_second\":%.17g,"
                "\"latency_ns\":",
                BENCHMARK_SCHEMA_VERSION, (unsigned long long)duration_ns,
                profile->producer_threads,
                (unsigned long long)profile->queue_capacity,
                (unsigned long long)profile->statement_bytes,
                (unsigned long long)profile->child_service_time_ns,
                profile->child_available ? "true" : "false",
                (unsigned long long)outcomes->attempted,
                (unsigned long long)outcomes->admitted,
                (unsigned long long)outcomes->dropped,
                (double)outcomes->admitted * 1000000000.0 / duration_ns) < 0 ||
        write_latency(output, &result->admission_latency) != 0 ||
        fprintf(output,
                "},\"execution\":{\"completed\":%llu,\"errors\":%llu,"
                "\"throughput_per_second\":%.17g},\"queue\":{"
                "\"high_water_mark\":%llu},\"shutdown\":{"
                "\"occupancy_at_stop\":%llu,\"admission_cutoff\":%llu,"
                "\"work_drained\":%llu,\"drain_duration_ns\":%llu},"
                "\"resources\":{\"user_cpu_ns\":%llu,\"system_cpu_ns\":%llu,"
                "\"resident_memory_bytes\":%llu,\"voluntary_context_switches\":"
                "%llu,"
                "\"involuntary_context_switches\":%llu}}\n",
                (unsigned long long)outcomes->completed,
                (unsigned long long)outcomes->failed,
                (double)outcomes->completed * 1000000000.0 / duration_ns,
                (unsigned long long)result->queue_high_water_mark,
                (unsigned long long)result->occupancy_at_stop,
                (unsigned long long)result->admission_cutoff,
                (unsigned long long)result->work_drained,
                (unsigned long long)result->shutdown_drain_duration_ns,
                (unsigned long long)resources->user_cpu_ns,
                (unsigned long long)resources->system_cpu_ns,
                (unsigned long long)resources->resident_memory_bytes,
                (unsigned long long)resources->voluntary_context_switches,
                (unsigned long long)resources->involuntary_context_switches) <
            0)
        return -1;
    return ferror(output) ? -1 : 0;
}
