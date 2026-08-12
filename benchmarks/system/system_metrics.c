#include "system_metrics.h"

#include <inttypes.h>
#include <string.h>

static const unsigned uneven_room_sizes[] = {
    9, 21, 4, 16, 13, 1, 27, 7, 18, 11, 4, 23, 10, 14, 1, 20, 8, 17, 6, 24,
};

const char *system_benchmark_layout_name(system_benchmark_layout_t layout)
{
    switch (layout)
    {
    case SYSTEM_LAYOUT_ONE_ROOM:
        return "one-room";
    case SYSTEM_LAYOUT_ONE_PLAYER_PER_ROOM:
        return "one-player-per-room";
    case SYSTEM_LAYOUT_UNEVEN_TWENTY_ROOMS:
        return "uneven-twenty-rooms";
    }
    return NULL;
}

int system_benchmark_room_for_client(system_benchmark_layout_t layout,
                                     unsigned client)
{
    unsigned total = 0;

    if (layout == SYSTEM_LAYOUT_ONE_ROOM)
        return 1;
    if (layout == SYSTEM_LAYOUT_ONE_PLAYER_PER_ROOM)
        return client < SYSTEM_BENCHMARK_REFERENCE_CLIENTS ? (int)client + 1
                                                           : -1;
    if (layout != SYSTEM_LAYOUT_UNEVEN_TWENTY_ROOMS ||
        client >= SYSTEM_BENCHMARK_REFERENCE_CLIENTS)
        return -1;
    for (size_t room = 0;
         room < sizeof uneven_room_sizes / sizeof uneven_room_sizes[0]; room++)
    {
        total += uneven_room_sizes[room];
        if (client < total)
            return (int)room + 1;
    }
    return -1;
}

int system_benchmark_reconcile(const system_benchmark_result_t *result,
                               benchmark_outcomes_t *outcomes)
{
    uint64_t offered = 0;
    uint64_t sent = 0;
    uint64_t disconnects = 0;
    uint64_t completed = 0;

    if (result == NULL || outcomes == NULL || result->clients == 0 ||
        result->per_client == NULL || result->command_interval_ms == 0 ||
        system_benchmark_layout_name(result->layout) == NULL)
        return -1;
    memset(outcomes, 0, sizeof *outcomes);
    for (unsigned i = 0; i < result->clients; i++)
    {
        const system_benchmark_client_metrics_t *client =
            &result->per_client[i];

        if (client->successful_sends > client->offered_commands)
            return -1;
        offered += client->offered_commands;
        sent += client->successful_sends;
        disconnects += client->disconnects;
        completed += client->successful_sends - client->disconnects;
        if (client->disconnects > client->successful_sends)
            return -1;
    }
    outcomes->attempted = offered;
    outcomes->admitted = sent;
    outcomes->completed = completed;
    outcomes->disconnected = disconnects;
    outcomes->dropped = offered - sent;
    return benchmark_outcomes_reconcile(outcomes);
}

int system_benchmark_write_configuration(
    FILE *output, const system_benchmark_result_t *result)
{
    if (output == NULL || result == NULL || result->per_client == NULL ||
        system_benchmark_layout_name(result->layout) == NULL)
        return -1;
    if (fprintf(output,
                "{\"clients\":%u,\"room_layout\":\"%s\","
                "\"command_interval_ms\":%u,\"reference_offered_commands_per_"
                "second\":%u,"
                "\"pushed_state_traffic\":{\"frames\":[",
                result->clients, system_benchmark_layout_name(result->layout),
                result->command_interval_ms,
                SYSTEM_BENCHMARK_REFERENCE_OFFERED_PER_SECOND) < 0)
        return -1;
    for (unsigned i = 0; i < result->clients; i++)
        if (fprintf(output, "%s%" PRIu64, i == 0 ? "" : ",",
                    result->per_client[i].state_frames) < 0)
            return -1;
    if (fputs("],\"longest_silence_ns\":[", output) == EOF)
        return -1;
    for (unsigned i = 0; i < result->clients; i++)
        if (fprintf(output, "%s%" PRIu64, i == 0 ? "" : ",",
                    result->per_client[i].longest_silence_ns) < 0)
            return -1;
    return fprintf(output,
                   "]},\"scenario_completion_ns\":%" PRIu64
                   ",\"resources\":{\"cpu_user_ns\":%" PRIu64
                   ",\"cpu_system_ns\":%" PRIu64
                   ",\"peak_memory_bytes\":%" PRIu64 ",\"descriptors\":%" PRIu64
                   ",\"processes\":%" PRIu64 ",\"threads\":%" PRIu64
                   ",\"voluntary_context_switches\":%" PRIu64
                   ",\"involuntary_context_switches\":%" PRIu64
                   ",\"shutdown_duration_ns\":%" PRIu64 "}}",
                   result->duration_ns, result->resources.cpu_user_ns,
                   result->resources.cpu_system_ns,
                   result->resources.peak_memory_bytes,
                   result->resources.descriptors, result->resources.processes,
                   result->resources.threads,
                   result->resources.voluntary_context_switches,
                   result->resources.involuntary_context_switches,
                   result->resources.shutdown_duration_ns) < 0
               ? -1
               : 0;
}
