#include "logger_metrics.h"

#include <string.h>

#include "libtetrisutil/logmsg.h"

static const benchmark_logger_profile_t logger_profiles[] = {
    {"producer-scaling", BENCHMARK_LOGGER_PROFILE_PRODUCER_SCALING, 1, 64},
    {"producer-scaling", BENCHMARK_LOGGER_PROFILE_PRODUCER_SCALING, 2, 64},
    {"producer-scaling", BENCHMARK_LOGGER_PROFILE_PRODUCER_SCALING, 4, 64},
    {"producer-scaling", BENCHMARK_LOGGER_PROFILE_PRODUCER_SCALING, 8, 64},
    {"producer-scaling", BENCHMARK_LOGGER_PROFILE_PRODUCER_SCALING, 16, 64},
    {"producer-scaling-system", BENCHMARK_LOGGER_PROFILE_PRODUCER_SCALING, 0,
     64},
    {"record-size-small", BENCHMARK_LOGGER_PROFILE_RECORD_SIZE, 1, 1},
    {"record-size-typical", BENCHMARK_LOGGER_PROFILE_RECORD_SIZE, 1, 64},
    {"record-size-maximum", BENCHMARK_LOGGER_PROFILE_RECORD_SIZE, 1,
     LOG_MSG_MAX - 1},
    {"record-size-oversized", BENCHMARK_LOGGER_PROFILE_RECORD_SIZE, 1,
     LOG_MSG_MAX},
    {"sink-normal", BENCHMARK_LOGGER_PROFILE_NORMAL_SINK, 1, 64},
    {"sink-slow", BENCHMARK_LOGGER_PROFILE_SLOW_SINK, 1, 64},
    {"receiver-paused", BENCHMARK_LOGGER_PROFILE_PAUSED_RECEIVER, 1, 64},
};

const benchmark_logger_profile_t *benchmark_logger_profiles(size_t *count)
{
    if (count != NULL)
        *count = sizeof logger_profiles / sizeof logger_profiles[0];
    return logger_profiles;
}

int benchmark_logger_profile_validate(const benchmark_logger_profile_t *profile)
{
    if (profile == NULL || profile->name == NULL || profile->name[0] == '\0' ||
        (int)profile->kind < 0 ||
        profile->kind > BENCHMARK_LOGGER_PROFILE_PAUSED_RECEIVER ||
        profile->record_bytes == 0 || profile->record_bytes > LOG_MSG_MAX)
        return -1;
    if (profile->kind == BENCHMARK_LOGGER_PROFILE_PRODUCER_SCALING)
        return profile->producers == 0 || profile->producers == 1 ||
                       profile->producers == 2 || profile->producers == 4 ||
                       profile->producers == 8 || profile->producers == 16
                   ? 0
                   : -1;
    return profile->producers == 1 ? 0 : -1;
}

int benchmark_logger_sample_validate(const benchmark_logger_sample_t *sample)
{
    if (sample == NULL || sample->elapsed_ns == 0 ||
        sample->send_latency.count != sample->attempted_datagrams ||
        sample->accepted_sends > sample->attempted_datagrams ||
        sample->channel_drops !=
            sample->attempted_datagrams - sample->accepted_sends ||
        sample->written_records > sample->accepted_sends ||
        sample->filtered_records >
            sample->accepted_sends - sample->written_records ||
        sample->database_drops > sample->accepted_sends -
                                     sample->written_records -
                                     sample->filtered_records ||
        sample->database_errors !=
            sample->accepted_sends - sample->written_records -
                sample->filtered_records - sample->database_drops)
        return -1;
    return 0;
}

static int write_json_string(FILE *output, const char *text)
{
    if (fputc('"', output) == EOF)
        return -1;
    for (const unsigned char *cursor = (const unsigned char *)text; *cursor;
         cursor++)
    {
        if (*cursor == '"' || *cursor == '\\')
        {
            if (fputc('\\', output) == EOF)
                return -1;
        }
        if (*cursor < 0x20)
        {
            if (fprintf(output, "\\u%04x", *cursor) < 0)
                return -1;
        }
        else if (fputc(*cursor, output) == EOF)
            return -1;
    }
    return fputc('"', output) == EOF ? -1 : 0;
}

static int
written_throughput_not_increased(const benchmark_logger_sample_t *previous,
                                 const benchmark_logger_sample_t *current)
{
    return (long double)current->written_records / current->elapsed_ns <=
           (long double)previous->written_records / previous->elapsed_ns;
}

int benchmark_logger_find_knee(const benchmark_logger_sample_t *samples,
                               size_t count, benchmark_logger_knee_t *knee)
{
    if (samples == NULL || knee == NULL || count == 0)
        return -1;
    memset(knee, 0, sizeof *knee);
    for (size_t i = 0; i < count; i++)
    {
        unsigned evidence = 0;

        if (benchmark_logger_sample_validate(&samples[i]) != 0)
            return -1;
        if (samples[i].channel_drops > 0)
            evidence |= BENCHMARK_LOGGER_KNEE_CHANNEL_DROPS;
        if (i > 0)
        {
            const benchmark_logger_sample_t *previous = &samples[i - 1];

            if (samples[i].attempted_datagrams >
                    previous->attempted_datagrams &&
                written_throughput_not_increased(previous, &samples[i]))
                evidence |= BENCHMARK_LOGGER_KNEE_WRITTEN_THROUGHPUT;
            if (previous->send_latency.p99_ns > 0 &&
                samples[i].send_latency.p99_ns >=
                    previous->send_latency.p99_ns &&
                samples[i].send_latency.p99_ns -
                        previous->send_latency.p99_ns >=
                    previous->send_latency.p99_ns)
                evidence |= BENCHMARK_LOGGER_KNEE_SEND_LATENCY;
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

static int write_sample(FILE *output, const benchmark_logger_sample_t *sample)
{
    return fprintf(
               output,
               "{\"elapsed_ns\":%llu,\"attempted_datagrams\":%llu,"
               "\"accepted_sends\":%llu,\"written_records\":%llu,"
               "\"filtered_records\":%llu,\"channel_drops\":%llu,"
               "\"database_drops\":%llu,\"database_errors\":%llu,"
               "\"bytes\":%llu,\"p99_send_latency_ns\":%llu,"
               "\"resources\":{\"user_cpu_ns\":%llu,"
               "\"system_cpu_ns\":%llu,\"resident_memory_bytes\":%llu,"
               "\"voluntary_context_switches\":%llu,"
               "\"involuntary_context_switches\":%llu}}",
               (unsigned long long)sample->elapsed_ns,
               (unsigned long long)sample->attempted_datagrams,
               (unsigned long long)sample->accepted_sends,
               (unsigned long long)sample->written_records,
               (unsigned long long)sample->filtered_records,
               (unsigned long long)sample->channel_drops,
               (unsigned long long)sample->database_drops,
               (unsigned long long)sample->database_errors,
               (unsigned long long)sample->bytes,
               (unsigned long long)sample->send_latency.p99_ns,
               (unsigned long long)sample->resources.user_cpu_ns,
               (unsigned long long)sample->resources.system_cpu_ns,
               (unsigned long long)sample->resources.resident_memory_bytes,
               (unsigned long long)sample->resources.voluntary_context_switches,
               (unsigned long long)
                   sample->resources.involuntary_context_switches) < 0
               ? -1
               : 0;
}

int benchmark_logger_write_json(FILE *output,
                                const benchmark_logger_profile_t *profile,
                                const benchmark_logger_sample_t *samples,
                                size_t count,
                                const benchmark_logger_knee_t *knee)
{
    if (output == NULL || benchmark_logger_profile_validate(profile) != 0 ||
        samples == NULL || count == 0 || knee == NULL ||
        (knee->found && knee->sample_index >= count))
        return -1;
    if (fprintf(output,
                "{\"schema_version\":\"%s\",\"benchmark\":\"logger\","
                "\"profile\":",
                BENCHMARK_SCHEMA_VERSION) < 0 ||
        write_json_string(output, profile->name) != 0 ||
        fprintf(output,
                ",\"producers\":%u,\"record_bytes\":%llu,"
                "\"observed_knee\":{",
                profile->producers,
                (unsigned long long)profile->record_bytes) < 0)
        return -1;
    if (knee->found)
    {
        if (fprintf(output, "\"sample_index\":%llu,\"evidence\":%u",
                    (unsigned long long)knee->sample_index, knee->evidence) < 0)
            return -1;
    }
    else if (fputs("\"sample_index\":null,\"evidence\":0", output) == EOF)
        return -1;
    if (fputs("},\"samples\":[", output) == EOF)
        return -1;
    for (size_t i = 0; i < count; i++)
    {
        if (benchmark_logger_sample_validate(&samples[i]) != 0 ||
            (i > 0 && fputc(',', output) == EOF) ||
            write_sample(output, &samples[i]) != 0)
            return -1;
    }
    return fputs("]}\n", output) == EOF || ferror(output) ? -1 : 0;
}
