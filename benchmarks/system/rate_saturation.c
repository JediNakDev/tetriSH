#include "rate_saturation.h"

#include <string.h>

static int write_sample(FILE *output,
                        const benchmark_system_rate_sample_t *sample)
{
    const char *status;

    switch (sample->status)
    {
    case BENCHMARK_SYSTEM_SAMPLE_COMPLETED:
        status = "completed";
        break;
    case BENCHMARK_SYSTEM_SAMPLE_FAILED:
        status = "failed";
        break;
    case BENCHMARK_SYSTEM_SAMPLE_TIMED_OUT:
        status = "timed_out";
        break;
    default:
        return -1;
    }
    return fprintf(output,
                   "{\"elapsed_ns\":%llu,\"interval_ms\":%llu,"
                   "\"status\":\"%s\",\"offered\":%llu,"
                   "\"admitted\":%llu,\"completed\":%llu,"
                   "\"failed\":%llu,\"timed_out\":%llu,"
                   "\"dropped\":%llu,\"pending\":%llu,"
                   "\"disconnected\":%llu,\"state_frames\":%llu,"
                   "\"p99_ns\":%llu,\"longest_client_silence_ns\":%llu,"
                   "\"shutdown_duration_ns\":%llu,"
                   "\"resources\":{\"user_cpu_ns\":%llu,"
                   "\"system_cpu_ns\":%llu,\"resident_memory_bytes\":%llu,"
                   "\"descriptors\":%llu,\"processes\":%llu,"
                   "\"threads\":%llu}}",
                   (unsigned long long)sample->elapsed_ns,
                   (unsigned long long)sample->interval_ms, status,
                   (unsigned long long)sample->outcomes.attempted,
                   (unsigned long long)sample->outcomes.admitted,
                   (unsigned long long)sample->outcomes.completed,
                   (unsigned long long)sample->outcomes.failed,
                   (unsigned long long)sample->outcomes.timed_out,
                   (unsigned long long)sample->outcomes.dropped,
                   (unsigned long long)sample->outcomes.pending,
                   (unsigned long long)sample->outcomes.disconnected,
                   (unsigned long long)sample->state_frames,
                   (unsigned long long)sample->latency.p99_ns,
                   (unsigned long long)sample->longest_client_silence_ns,
                   (unsigned long long)sample->shutdown_duration_ns,
                   (unsigned long long)sample->resources.user_cpu_ns,
                   (unsigned long long)sample->resources.system_cpu_ns,
                   (unsigned long long)sample->resources.resident_memory_bytes,
                   (unsigned long long)sample->resources.descriptors,
                   (unsigned long long)sample->resources.processes,
                   (unsigned long long)sample->resources.threads) < 0
               ? -1
               : 0;
}

int benchmark_system_rate_sample_validate(
    const benchmark_system_rate_sample_t *sample)
{
    if (sample == NULL || sample->elapsed_ns == 0 ||
        sample->status > BENCHMARK_SYSTEM_SAMPLE_TIMED_OUT ||
        (sample->status == BENCHMARK_SYSTEM_SAMPLE_COMPLETED &&
         sample->latency.count == 0))
        return -1;
    return benchmark_outcomes_reconcile(&sample->outcomes);
}

int benchmark_system_rate_find_knee(
    const benchmark_system_rate_sample_t *samples, size_t count,
    benchmark_system_rate_knee_t *knee)
{
    if (samples == NULL || knee == NULL || count == 0)
        return -1;
    memset(knee, 0, sizeof *knee);
    for (size_t i = 0; i < count; i++)
    {
        unsigned evidence = 0;

        if (benchmark_system_rate_sample_validate(&samples[i]) != 0)
            return -1;
        if (samples[i].outcomes.dropped > 0)
            evidence |= BENCHMARK_SYSTEM_KNEE_DROPS;
        if (samples[i].outcomes.disconnected > 0)
            evidence |= BENCHMARK_SYSTEM_KNEE_DISCONNECTS;
        if (i > 0)
        {
            const benchmark_system_rate_sample_t *previous = &samples[i - 1];
            long double previous_offered_rate =
                (long double)previous->outcomes.attempted * 1000000000.0L /
                previous->elapsed_ns;
            long double offered_rate =
                (long double)samples[i].outcomes.attempted * 1000000000.0L /
                samples[i].elapsed_ns;
            long double previous_completed_rate =
                (long double)previous->outcomes.completed * 1000000000.0L /
                previous->elapsed_ns;
            long double completed_rate =
                (long double)samples[i].outcomes.completed * 1000000000.0L /
                samples[i].elapsed_ns;

            if (offered_rate > previous_offered_rate &&
                completed_rate <= previous_completed_rate)
                evidence |= BENCHMARK_SYSTEM_KNEE_THROUGHPUT;
            if (previous->latency.p99_ns > 0 &&
                samples[i].latency.p99_ns >= previous->latency.p99_ns &&
                samples[i].latency.p99_ns - previous->latency.p99_ns >=
                    previous->latency.p99_ns)
                evidence |= BENCHMARK_SYSTEM_KNEE_TAIL_LATENCY;
        }
        if (evidence != 0)
        {
            knee->found = 1;
            knee->sample_index = i;
            knee->evidence = evidence;
            return 0;
        }
    }
    return 0;
}

int benchmark_system_rate_write_json(
    FILE *output, const benchmark_system_rate_sample_t *sweep,
    size_t sweep_count, const benchmark_system_rate_knee_t *knee,
    const benchmark_system_rate_sample_t *minutes, size_t minute_count)
{
    if (output == NULL || sweep == NULL || sweep_count == 0 || knee == NULL ||
        (minute_count > 0 && minutes == NULL) ||
        (knee->found &&
         (knee->sample_index >= sweep_count || knee->evidence == 0)))
        return -1;
    if (fprintf(output, "{\"schema_version\":\"1.0.0\","
                        "\"benchmark\":\"system-rate-saturation\","
                        "\"observed_knee\":{") < 0)
        return -1;
    if (knee->found)
    {
        if (fprintf(output, "\"sample_index\":%llu,\"evidence\":%u",
                    (unsigned long long)knee->sample_index, knee->evidence) < 0)
            return -1;
    }
    else if (fputs("\"sample_index\":null,\"evidence\":0", output) == EOF)
        return -1;
    if (fputs("},\"rate_sweep\":[", output) == EOF)
        return -1;
    for (size_t i = 0; i < sweep_count; i++)
    {
        if (benchmark_system_rate_sample_validate(&sweep[i]) != 0 ||
            (i > 0 && fputc(',', output) == EOF) ||
            write_sample(output, &sweep[i]) != 0)
            return -1;
    }
    if (fputs("],\"minute_windows\":[", output) == EOF)
        return -1;
    for (size_t i = 0; i < minute_count; i++)
    {
        if (benchmark_system_rate_sample_validate(&minutes[i]) != 0 ||
            (i > 0 && fputc(',', output) == EOF) ||
            write_sample(output, &minutes[i]) != 0)
            return -1;
    }
    return fputs("]}\n", output) == EOF || ferror(output) ? -1 : 0;
}
