#include "battle_royale.h"

#include <string.h>

static const char *target_mode_name(benchmark_battle_royale_target_mode_t mode)
{
    switch (mode)
    {
    case BENCHMARK_BATTLE_ROYALE_IDLE_TARGETS:
        return "idle";
    case BENCHMARK_BATTLE_ROYALE_TICKING_TARGETS:
        return "ticking";
    case BENCHMARK_BATTLE_ROYALE_SIMULTANEOUS_TARGETS:
        return "simultaneous-attacks";
    }
    return NULL;
}

static int supported_room_count(unsigned rooms, unsigned maximum)
{
    return rooms == maximum || rooms == 2 || rooms == 4 || rooms == 8 ||
           rooms == 16;
}

int benchmark_battle_royale_profile_validate(
    const benchmark_battle_royale_profile_t *profile)
{
    if (profile == NULL || profile->active_rooms < 2 ||
        profile->supported_max_rooms < 2 ||
        profile->active_rooms > profile->supported_max_rooms ||
        !supported_room_count(profile->active_rooms,
                              profile->supported_max_rooms) ||
        profile->concurrent_attackers == 0 ||
        profile->concurrent_attackers > profile->active_rooms ||
        profile->burst_size == 0 ||
        target_mode_name(profile->target_mode) == NULL)
        return -1;
    return 0;
}

void benchmark_battle_royale_result_init(
    benchmark_battle_royale_result_t *result,
    const benchmark_battle_royale_profile_t *profile,
    benchmark_histogram_bin_t *latency_storage, size_t latency_capacity)
{
    memset(result, 0, sizeof *result);
    result->profile = *profile;
    benchmark_histogram_init(
        &result->emission_to_next_target_garbage_observation_latency,
        latency_storage, latency_capacity);
    benchmark_histogram_init(&result->ordinary_command_latency,
                             latency_storage + latency_capacity,
                             latency_capacity);
}

int benchmark_battle_royale_record_offer(
    benchmark_battle_royale_result_t *result,
    benchmark_battle_royale_admission_t admission, uint64_t ipc_queue_occupancy)
{
    if (result == NULL ||
        benchmark_battle_royale_profile_validate(&result->profile) != 0 ||
        (int)admission < 0 || admission > BENCHMARK_BATTLE_ROYALE_DROPPED)
        return -1;
    result->outcomes.attempted++;
    if (admission == BENCHMARK_BATTLE_ROYALE_DROPPED)
    {
        result->outcomes.dropped++;
        return 0;
    }
    result->outcomes.admitted++;
    result->outcomes.pending++;
    if (ipc_queue_occupancy > result->resources.ipc_queue_high_water_mark)
        result->resources.ipc_queue_high_water_mark = ipc_queue_occupancy;
    return 0;
}

int benchmark_battle_royale_record_observation(
    benchmark_battle_royale_result_t *result,
    benchmark_battle_royale_observation_t observation, uint64_t latency_ns)
{
    if (result == NULL || (int)observation < 0 ||
        observation > BENCHMARK_BATTLE_ROYALE_DUPLICATE)
        return -1;
    if (observation == BENCHMARK_BATTLE_ROYALE_DUPLICATE)
    {
        result->duplicated++;
        return 0;
    }
    if (result->outcomes.pending == 0 ||
        benchmark_histogram_record(
            &result->emission_to_next_target_garbage_observation_latency,
            latency_ns) != 0)
        return -1;
    result->outcomes.pending--;
    result->delivered++;
    if (observation == BENCHMARK_BATTLE_ROYALE_APPLIED)
        result->outcomes.completed++;
    else
        result->outcomes.failed++;
    return 0;
}

int benchmark_battle_royale_record_target_tick(
    benchmark_battle_royale_result_t *result, uint64_t silence_ns)
{
    if (result == NULL)
        return -1;
    result->target_ticks++;
    if (silence_ns > result->longest_target_tick_silence_ns)
        result->longest_target_tick_silence_ns = silence_ns;
    return 0;
}

int benchmark_battle_royale_record_ordinary_command(
    benchmark_battle_royale_result_t *result, uint64_t latency_ns)
{
    if (result == NULL)
        return -1;
    return benchmark_histogram_record(&result->ordinary_command_latency,
                                      latency_ns);
}

int benchmark_battle_royale_result_validate(
    const benchmark_battle_royale_result_t *result)
{
    if (result == NULL ||
        benchmark_battle_royale_profile_validate(&result->profile) != 0 ||
        result->delivered !=
            result->outcomes.completed + result->outcomes.failed ||
        result->emission_to_next_target_garbage_observation_latency.count !=
            result->delivered ||
        benchmark_outcomes_reconcile(&result->outcomes) != 0)
        return -1;
    return 0;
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

int benchmark_battle_royale_write_json(
    FILE *output, const benchmark_battle_royale_result_t *result,
    uint64_t duration_ns)
{
    const benchmark_battle_royale_profile_t *profile;
    const benchmark_outcomes_t *outcomes;
    const benchmark_battle_royale_resources_t *resources;

    if (output == NULL || duration_ns == 0 ||
        benchmark_battle_royale_result_validate(result) != 0)
        return -1;
    profile = &result->profile;
    outcomes = &result->outcomes;
    resources = &result->resources;
    if (fprintf(output,
                "{\"schema_version\":\"%s\",\"benchmark\":\"battle-royale\","
                "\"duration_ns\":%llu,\"configuration\":{"
                "\"active_rooms\":%u,\"supported_max_rooms\":%u,"
                "\"concurrent_attackers\":%u,\"burst_size\":%u,"
                "\"deterministic_seed\":%u,\"target_mode\":\"%s\"},"
                "\"pairing\":\"emission-to-next-target-garbage observation "
                "latency: an upper-bound proxy, not an acknowledgement\","
                "\"outcomes\":{\"offered\":%llu,\"admitted\":%llu,"
                "\"delivered\":%llu,\"applied\":%llu,\"failed\":%llu,"
                "\"dropped\":%llu,\"duplicated\":%llu,\"pending\":%llu,"
                "\"throughput_per_second\":%.17g},\"latency_ns\":{"
                "\"emission_to_next_target_garbage_observation\":",
                BENCHMARK_SCHEMA_VERSION, (unsigned long long)duration_ns,
                profile->active_rooms, profile->supported_max_rooms,
                profile->concurrent_attackers, profile->burst_size,
                profile->deterministic_seed,
                target_mode_name(profile->target_mode),
                (unsigned long long)outcomes->attempted,
                (unsigned long long)outcomes->admitted,
                (unsigned long long)result->delivered,
                (unsigned long long)outcomes->completed,
                (unsigned long long)outcomes->failed,
                (unsigned long long)outcomes->dropped,
                (unsigned long long)result->duplicated,
                (unsigned long long)outcomes->pending,
                (double)result->delivered * 1000000000.0 / duration_ns) < 0 ||
        write_latency(
            output,
            &result->emission_to_next_target_garbage_observation_latency) !=
            0 ||
        fputs(",\"ordinary_command\":", output) == EOF ||
        write_latency(output, &result->ordinary_command_latency) != 0 ||
        fprintf(output,
                "},\"target_progress\":{\"ticks\":%llu,"
                "\"longest_tick_silence_ns\":%llu},\"recovery\":{"
                "\"drain_duration_ns\":%llu},\"resources\":{"
                "\"user_cpu_ns\":%llu,\"system_cpu_ns\":%llu,"
                "\"resident_memory_bytes\":%llu,"
                "\"voluntary_context_switches\":%llu,"
                "\"involuntary_context_switches\":%llu,"
                "\"ipc_queue_high_water_mark\":%llu}}\n",
                (unsigned long long)result->target_ticks,
                (unsigned long long)result->longest_target_tick_silence_ns,
                (unsigned long long)result->drain_duration_ns,
                (unsigned long long)resources->user_cpu_ns,
                (unsigned long long)resources->system_cpu_ns,
                (unsigned long long)resources->resident_memory_bytes,
                (unsigned long long)resources->voluntary_context_switches,
                (unsigned long long)resources->involuntary_context_switches,
                (unsigned long long)resources->ipc_queue_high_water_mark) < 0)
        return -1;
    return ferror(output) ? -1 : 0;
}
