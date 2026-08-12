#include "tick_fanout.h"

static int valid_client_count(unsigned clients)
{
    return clients == 1 || clients == 16 || clients == 64 || clients == 128 ||
           clients == 254;
}

const char *
benchmark_tick_fanout_layout_name(benchmark_tick_fanout_layout_t layout)
{
    switch (layout)
    {
    case BENCHMARK_TICK_FANOUT_ONE_LARGE_ROOM:
        return "one-large-room";
    case BENCHMARK_TICK_FANOUT_MANY_SMALL_ROOMS:
        return "many-small-rooms";
    case BENCHMARK_TICK_FANOUT_UNEVEN_TWENTY_ROOMS:
        return "uneven-twenty-rooms";
    }
    return NULL;
}

uint64_t benchmark_tick_fanout_cadence_error_ns(uint64_t observed_interval_ns,
                                                uint64_t expected_interval_ns)
{
    return observed_interval_ns >= expected_interval_ns
               ? observed_interval_ns - expected_interval_ns
               : expected_interval_ns - observed_interval_ns;
}

int benchmark_tick_fanout_profile_validate(
    const benchmark_tick_fanout_profile_t *profile)
{
    if (profile == NULL || !valid_client_count(profile->clients) ||
        profile->slow_readers > profile->clients ||
        profile->configured_tick_interval_ms == 0 ||
        benchmark_tick_fanout_layout_name(profile->layout) == NULL ||
        (profile->internal_jitter_observable != 0 &&
         profile->internal_jitter_observable != 1))
        return -1;
    return 0;
}

static int client_valid(const benchmark_tick_fanout_client_t *client)
{
    if (client->missed_observations > client->expected_observation_windows ||
        client->cadence_error.count != client->expected_observation_windows -
                                           client->missed_observations ||
        client->coalesced_observations > client->cadence_error.count)
        return -1;
    return 0;
}

int benchmark_tick_fanout_result_validate(
    const benchmark_tick_fanout_profile_t *profile,
    const benchmark_tick_fanout_result_t *result)
{
    if (benchmark_tick_fanout_profile_validate(profile) != 0 ||
        result == NULL || result->clients == NULL ||
        result->client_count != profile->clients ||
        result->expected_ticks == 0 ||
        result->healthy_fanout_completions > result->expected_ticks ||
        (profile->internal_jitter_observable &&
         result->internal_scheduled_jitter.count != result->expected_ticks) ||
        (!profile->internal_jitter_observable &&
         result->internal_scheduled_jitter.count != 0))
        return -1;
    for (size_t i = 0; i < result->client_count; i++)
        if (client_valid(&result->clients[i]) != 0)
            return -1;
    return 0;
}

static int write_latency(FILE *output,
                         const benchmark_latency_summary_t *latency)
{
    if (latency->count == 0)
        return fputs("{\"count\":0,\"p50_ns\":null,\"p95_ns\":null,"
                     "\"p99_ns\":null,\"p999_ns\":null,\"maximum_ns\":null}",
                     output) == EOF
                   ? -1
                   : 0;
    return fprintf(output,
                   "{\"count\":%llu,\"p50_ns\":%llu,\"p95_ns\":%llu,"
                   "\"p99_ns\":%llu,\"p999_ns\":%llu,\"maximum_ns\":%llu}",
                   (unsigned long long)latency->count,
                   (unsigned long long)latency->p50_ns,
                   (unsigned long long)latency->p95_ns,
                   (unsigned long long)latency->p99_ns,
                   (unsigned long long)latency->p999_ns,
                   (unsigned long long)latency->maximum_ns) < 0
               ? -1
               : 0;
}

static int write_client(FILE *output,
                        const benchmark_tick_fanout_client_t *client)
{
    return fprintf(
               output,
               "{\"expected_observation_windows\":%llu,"
               "\"received_frames\":%llu,\"missed_observations\":%llu,"
               "\"coalesced_observations\":%llu,\"longest_silence_ns\":%llu,"
               "\"cadence_error_ns\":",
               (unsigned long long)client->expected_observation_windows,
               (unsigned long long)client->received_frames,
               (unsigned long long)client->missed_observations,
               (unsigned long long)client->coalesced_observations,
               (unsigned long long)client->longest_silence_ns) < 0
               ? -1
           : write_latency(output, &client->cadence_error) != 0 ||
                   fputc('}', output) == EOF
               ? -1
               : 0;
}

int benchmark_tick_fanout_write_json(
    FILE *output, const benchmark_tick_fanout_profile_t *profile,
    const benchmark_tick_fanout_result_t *result)
{
    uint64_t received_frames = 0;

    if (output == NULL ||
        benchmark_tick_fanout_result_validate(profile, result) != 0)
        return -1;
    for (size_t i = 0; i < result->client_count; i++)
    {
        if (UINT64_MAX - received_frames < result->clients[i].received_frames)
            return -1;
        received_frames += result->clients[i].received_frames;
    }
    if (fprintf(output,
                "{\"schema_version\":\"%s\",\"benchmark\":\"room-tick-fanout\","
                "\"configuration\":{\"layout\":\"%s\",\"clients\":%u,"
                "\"slow_readers\":%u,\"configured_tick_interval_ms\":%u},"
                "\"internal_scheduled_jitter_ns\":",
                BENCHMARK_SCHEMA_VERSION,
                benchmark_tick_fanout_layout_name(profile->layout),
                profile->clients, profile->slow_readers,
                profile->configured_tick_interval_ms) < 0 ||
        write_latency(output, &result->internal_scheduled_jitter) != 0 ||
        fprintf(output,
                ",\"fanout\":{\"expected_ticks\":%llu,"
                "\"healthy_completions\":%llu,\"queue_high_water_mark\":%llu,"
                "\"disconnects\":%llu,\"drops\":%llu,"
                "\"frames_per_tick\":%.17g},\"clients\":[",
                (unsigned long long)result->expected_ticks,
                (unsigned long long)result->healthy_fanout_completions,
                (unsigned long long)result->queue_high_water_mark,
                (unsigned long long)result->disconnects,
                (unsigned long long)result->drops,
                (double)received_frames / result->expected_ticks) < 0)
        return -1;
    for (size_t i = 0; i < result->client_count; i++)
        if ((i > 0 && fputc(',', output) == EOF) ||
            write_client(output, &result->clients[i]) != 0)
            return -1;
    return fprintf(
               output,
               "],\"resources\":{\"user_cpu_ns\":%llu,"
               "\"system_cpu_ns\":%llu,\"resident_memory_bytes\":%llu,"
               "\"descriptors\":%llu,\"voluntary_context_switches\":%llu,"
               "\"involuntary_context_switches\":%llu}}\n",
               (unsigned long long)result->resources.user_cpu_ns,
               (unsigned long long)result->resources.system_cpu_ns,
               (unsigned long long)result->resources.resident_memory_bytes,
               (unsigned long long)result->resources.descriptors,
               (unsigned long long)result->resources.voluntary_context_switches,
               (unsigned long long)
                   result->resources.involuntary_context_switches) < 0 ||
                   ferror(output)
               ? -1
               : 0;
}
