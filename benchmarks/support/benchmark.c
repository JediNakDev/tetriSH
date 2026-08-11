#define _POSIX_C_SOURCE 200809L

#include "benchmark.h"

#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <sys/utsname.h>
#include <time.h>
#include <unistd.h>

#ifndef BENCHMARK_BUILD_FLAGS
#define BENCHMARK_BUILD_FLAGS "unknown"
#endif

uint64_t benchmark_monotonic_now_ns(void)
{
    struct timespec now;
#if defined(CLOCK_MONOTONIC_RAW)
    const clockid_t clock_id = CLOCK_MONOTONIC_RAW;
#else
    const clockid_t clock_id = CLOCK_MONOTONIC;
#endif

    if (clock_gettime(clock_id, &now) != 0)
        return 0;
    return (uint64_t)now.tv_sec * UINT64_C(1000000000) + (uint64_t)now.tv_nsec;
}

void benchmark_histogram_init(benchmark_histogram_t *histogram,
                              benchmark_histogram_bin_t *storage,
                              size_t capacity)
{
    memset(histogram, 0, sizeof *histogram);
    histogram->bins = storage;
    histogram->capacity = capacity;
    if (storage != NULL && capacity > 0)
        memset(storage, 0, capacity * sizeof *storage);
}

int benchmark_histogram_record(benchmark_histogram_t *histogram,
                               uint64_t latency_ns)
{
    size_t position = 0;

    while (position < histogram->used &&
           histogram->bins[position].value_ns < latency_ns)
        position++;
    if (position < histogram->used &&
        histogram->bins[position].value_ns == latency_ns)
    {
        histogram->bins[position].count++;
    }
    else
    {
        if (histogram->used == histogram->capacity || histogram->bins == NULL)
            return -1;
        memmove(&histogram->bins[position + 1], &histogram->bins[position],
                (histogram->used - position) * sizeof histogram->bins[0]);
        histogram->bins[position].value_ns = latency_ns;
        histogram->bins[position].count = 1;
        histogram->used++;
    }

    if (histogram->count == 0 || latency_ns < histogram->minimum_ns)
        histogram->minimum_ns = latency_ns;
    if (histogram->count == 0 || latency_ns > histogram->maximum_ns)
        histogram->maximum_ns = latency_ns;
    histogram->count++;
    histogram->sum += (long double)latency_ns;
    histogram->sum_squares += (long double)latency_ns * (long double)latency_ns;
    return 0;
}

static uint64_t percentile(const benchmark_histogram_t *histogram,
                           uint64_t numerator, uint64_t denominator)
{
    uint64_t quotient = histogram->count / denominator;
    uint64_t remainder = histogram->count % denominator;
    uint64_t rank = quotient * numerator +
                    (remainder * numerator + denominator - 1) / denominator;
    uint64_t cumulative = 0;

    if (rank == 0)
        rank = 1;
    for (size_t i = 0; i < histogram->used; i++)
    {
        cumulative += histogram->bins[i].count;
        if (cumulative >= rank)
            return histogram->bins[i].value_ns;
    }
    return histogram->maximum_ns;
}

int benchmark_histogram_summarize(const benchmark_histogram_t *histogram,
                                  benchmark_latency_summary_t *summary)
{
    long double mean;
    long double variance;

    if (histogram == NULL || summary == NULL || histogram->count == 0)
        return -1;
    memset(summary, 0, sizeof *summary);
    summary->count = histogram->count;
    summary->minimum_ns = histogram->minimum_ns;
    summary->p50_ns = percentile(histogram, 50, 100);
    summary->p95_ns = percentile(histogram, 95, 100);
    summary->p99_ns = percentile(histogram, 99, 100);
    summary->p999_ns = percentile(histogram, 999, 1000);
    summary->maximum_ns = histogram->maximum_ns;
    mean = histogram->sum / (long double)histogram->count;
    variance =
        histogram->sum_squares / (long double)histogram->count - mean * mean;
    if (variance < 0)
        variance = 0;
    summary->mean_ns = (double)mean;
    summary->standard_deviation_ns = sqrt((double)variance);
    return 0;
}

int benchmark_outcomes_reconcile(const benchmark_outcomes_t *outcomes)
{
    uint64_t terminal;

    if (outcomes == NULL)
        return -1;
    terminal = outcomes->completed + outcomes->failed + outcomes->timed_out +
               outcomes->disconnected + outcomes->pending;
    if (outcomes->admitted != terminal)
        return -1;
    if (outcomes->attempted != outcomes->admitted + outcomes->dropped)
        return -1;
    return 0;
}

int benchmark_profile_validate(const benchmark_profile_t *profile)
{
    if (profile == NULL || profile->name == NULL || profile->name[0] == '\0' ||
        profile->warmup_ns == 0 || profile->measurement_ns == 0)
        return -1;
    if (profile->endurance)
        return profile->repetitions >= 1 ? 0 : -1;
    return profile->repetitions >= BENCHMARK_MIN_SHORT_REPETITIONS ? 0 : -1;
}

int benchmark_run_profile(const benchmark_profile_t *profile,
                          benchmark_phase_fn callback, void *context)
{
    if (benchmark_profile_validate(profile) != 0 || callback == NULL)
        return -1;
    for (unsigned repetition = 0; repetition < profile->repetitions;
         repetition++)
    {
        if (callback(BENCHMARK_PHASE_WARMUP, repetition, profile->warmup_ns,
                     context) != 0)
            return -1;
        if (callback(BENCHMARK_PHASE_MEASUREMENT, repetition,
                     profile->measurement_ns, context) != 0)
            return -1;
    }
    return 0;
}

static void trim(char *text)
{
    size_t length = strlen(text);
    while (length > 0 &&
           (text[length - 1] == '\n' || text[length - 1] == '\r' ||
            text[length - 1] == ' ' || text[length - 1] == '\t'))
        text[--length] = '\0';
}

static int capture_command(const char *command, char *output, size_t size)
{
    FILE *pipe;

    if (size == 0)
        return -1;
    output[0] = '\0';
    pipe = popen(command, "r");
    if (pipe == NULL)
        return -1;
    if (fgets(output, (int)size, pipe) == NULL)
        output[0] = '\0';
    (void)pclose(pipe);
    trim(output);
    return output[0] == '\0' ? -1 : 0;
}

int benchmark_environment_capture(benchmark_environment_t *environment)
{
    struct utsname system_info;

    if (environment == NULL)
        return -1;
    memset(environment, 0, sizeof *environment);
    if (gethostname(environment->host, sizeof environment->host) != 0)
        strcpy(environment->host, "unknown");
    environment->host[sizeof environment->host - 1] = '\0';
    if (uname(&system_info) == 0)
        snprintf(environment->os, sizeof environment->os, "%s %s %s",
                 system_info.sysname, system_info.release, system_info.machine);
    else
        strcpy(environment->os, "unknown");

#if defined(__APPLE__)
    if (capture_command("sysctl -n machdep.cpu.brand_string 2>/dev/null",
                        environment->cpu, sizeof environment->cpu) != 0)
        strcpy(environment->cpu, "unknown");
    if (capture_command("sysctl -n hw.memsize 2>/dev/null", environment->memory,
                        sizeof environment->memory) != 0)
        strcpy(environment->memory, "unknown");
#elif defined(__linux__)
    long pages;
    long page_size;

    if (capture_command(
            "sed -n 's/^model name[[:space:]]*: //p' /proc/cpuinfo | head -1",
            environment->cpu, sizeof environment->cpu) != 0)
        strcpy(environment->cpu, "unknown");
    pages = sysconf(_SC_PHYS_PAGES);
    page_size = sysconf(_SC_PAGESIZE);
    if (pages > 0 && page_size > 0)
        snprintf(environment->memory, sizeof environment->memory, "%llu",
                 (unsigned long long)pages * (unsigned long long)page_size);
    else
        strcpy(environment->memory, "unknown");
#else
    strcpy(environment->cpu, "unknown");
    strcpy(environment->memory, "unknown");
#endif

#if defined(__clang__)
    snprintf(environment->compiler, sizeof environment->compiler, "clang %s",
             __clang_version__);
#elif defined(__GNUC__)
    snprintf(environment->compiler, sizeof environment->compiler, "gcc %s",
             __VERSION__);
#else
    strcpy(environment->compiler, "unknown");
#endif
    snprintf(environment->flags, sizeof environment->flags, "%s",
             BENCHMARK_BUILD_FLAGS);
    if (capture_command("openssl version 2>/dev/null", environment->openssl,
                        sizeof environment->openssl) != 0)
        strcpy(environment->openssl, "unknown");
    if (capture_command("java -version 2>&1", environment->java,
                        sizeof environment->java) != 0)
        strcpy(environment->java, "unknown");
    if (capture_command("git rev-parse HEAD 2>/dev/null",
                        environment->git_revision,
                        sizeof environment->git_revision) != 0)
        strcpy(environment->git_revision, "unknown");
    environment->git_dirty =
        system("git diff-index --quiet HEAD -- >/dev/null 2>&1") != 0;
    return 0;
}

int benchmark_measure_instrumentation_overhead(
    uint64_t iterations, benchmark_instrumentation_overhead_t *result)
{
    benchmark_histogram_bin_t storage[64];
    benchmark_histogram_t histogram;
    volatile uint64_t sink = 0;
    uint64_t started;

    if (iterations == 0 || result == NULL)
        return -1;
    memset(result, 0, sizeof *result);
    result->iterations = iterations;

    started = benchmark_monotonic_now_ns();
    if (started == 0)
        return -1;
    for (uint64_t i = 0; i < iterations; i++)
        sink += i & 63;
    result->disabled_duration_ns = benchmark_monotonic_now_ns() - started;

    benchmark_histogram_init(&histogram, storage,
                             sizeof storage / sizeof storage[0]);
    started = benchmark_monotonic_now_ns();
    if (started == 0)
        return -1;
    for (uint64_t i = 0; i < iterations; i++)
    {
        sink += i & 63;
        if (benchmark_histogram_record(&histogram, i & 63) != 0)
            return -1;
    }
    result->enabled_duration_ns = benchmark_monotonic_now_ns() - started;
    (void)sink;
    return histogram.count == iterations ? 0 : -1;
}

static int write_json_string(FILE *output, const char *text)
{
    if (fputc('"', output) == EOF)
        return -1;
    for (const unsigned char *cursor = (const unsigned char *)text; *cursor;
         cursor++)
    {
        switch (*cursor)
        {
        case '"':
            if (fputs("\\\"", output) == EOF)
                return -1;
            break;
        case '\\':
            if (fputs("\\\\", output) == EOF)
                return -1;
            break;
        case '\b':
            if (fputs("\\b", output) == EOF)
                return -1;
            break;
        case '\f':
            if (fputs("\\f", output) == EOF)
                return -1;
            break;
        case '\n':
            if (fputs("\\n", output) == EOF)
                return -1;
            break;
        case '\r':
            if (fputs("\\r", output) == EOF)
                return -1;
            break;
        case '\t':
            if (fputs("\\t", output) == EOF)
                return -1;
            break;
        default:
            if (*cursor < 0x20)
            {
                if (fprintf(output, "\\u%04x", *cursor) < 0)
                    return -1;
            }
            else if (fputc(*cursor, output) == EOF)
                return -1;
        }
    }
    return fputc('"', output) == EOF ? -1 : 0;
}

static int write_field(FILE *output, const char *name, const char *value)
{
    return fprintf(output, "\"%s\":", name) < 0 ||
                   write_json_string(output, value) != 0
               ? -1
               : 0;
}

int benchmark_write_json(FILE *output, const char *benchmark_name,
                         const char *configuration_json, uint64_t duration_ns,
                         const benchmark_environment_t *environment,
                         const benchmark_outcomes_t *outcomes,
                         const benchmark_histogram_t *histogram)
{
    benchmark_latency_summary_t latency;

    if (output == NULL || benchmark_name == NULL ||
        configuration_json == NULL || environment == NULL ||
        benchmark_outcomes_reconcile(outcomes) != 0 ||
        benchmark_histogram_summarize(histogram, &latency) != 0)
        return -1;
    if (fprintf(output, "{\"schema_version\":\"%s\",\"name\":",
                BENCHMARK_SCHEMA_VERSION) < 0 ||
        write_json_string(output, benchmark_name) != 0 ||
        fputs(",\"environment\":{", output) == EOF ||
        write_field(output, "host", environment->host) != 0 ||
        fputc(',', output) == EOF ||
        write_field(output, "os", environment->os) != 0 ||
        fputc(',', output) == EOF ||
        write_field(output, "cpu", environment->cpu) != 0 ||
        fputc(',', output) == EOF ||
        write_field(output, "memory_bytes", environment->memory) != 0 ||
        fputc(',', output) == EOF ||
        write_field(output, "compiler", environment->compiler) != 0 ||
        fputc(',', output) == EOF ||
        write_field(output, "flags", environment->flags) != 0 ||
        fputc(',', output) == EOF ||
        write_field(output, "openssl", environment->openssl) != 0 ||
        fputc(',', output) == EOF ||
        write_field(output, "java", environment->java) != 0 ||
        fputc(',', output) == EOF ||
        write_field(output, "git_revision", environment->git_revision) != 0 ||
        fprintf(output,
                ",\"dirty\":%s},\"configuration\":%s,\"duration_ns\":%llu,",
                environment->git_dirty ? "true" : "false", configuration_json,
                (unsigned long long)duration_ns) < 0)
        return -1;

    if (fprintf(output,
                "\"outcomes\":{\"attempted\":%llu,\"admitted\":%llu,"
                "\"completed\":%llu,\"failed\":%llu,\"timed_out\":%llu,"
                "\"disconnected\":%llu,\"dropped\":%llu,\"pending\":%llu},",
                (unsigned long long)outcomes->attempted,
                (unsigned long long)outcomes->admitted,
                (unsigned long long)outcomes->completed,
                (unsigned long long)outcomes->failed,
                (unsigned long long)outcomes->timed_out,
                (unsigned long long)outcomes->disconnected,
                (unsigned long long)outcomes->dropped,
                (unsigned long long)outcomes->pending) < 0 ||
        fprintf(output,
                "\"latency_ns\":{\"count\":%llu,\"minimum\":%llu,"
                "\"p50\":%llu,\"p95\":%llu,\"p99\":%llu,\"p99.9\":%llu,"
                "\"maximum\":%llu,\"mean\":%.17g,\"standard_deviation\":%.17g},"
                "\"histogram\":{\"unit\":\"ns\",\"bins\":[",
                (unsigned long long)latency.count,
                (unsigned long long)latency.minimum_ns,
                (unsigned long long)latency.p50_ns,
                (unsigned long long)latency.p95_ns,
                (unsigned long long)latency.p99_ns,
                (unsigned long long)latency.p999_ns,
                (unsigned long long)latency.maximum_ns, latency.mean_ns,
                latency.standard_deviation_ns) < 0)
        return -1;
    for (size_t i = 0; i < histogram->used; i++)
    {
        if (i > 0 && fputc(',', output) == EOF)
            return -1;
        if (fprintf(output, "[%llu,%llu]",
                    (unsigned long long)histogram->bins[i].value_ns,
                    (unsigned long long)histogram->bins[i].count) < 0)
            return -1;
    }
    return fputs("]}}\n", output) == EOF || ferror(output) ? -1 : 0;
}

void benchmark_write_summary(FILE *output, const char *benchmark_name,
                             const benchmark_outcomes_t *outcomes,
                             const benchmark_histogram_t *histogram)
{
    benchmark_latency_summary_t latency;

    if (output == NULL || benchmark_name == NULL || outcomes == NULL ||
        benchmark_histogram_summarize(histogram, &latency) != 0)
        return;
    fprintf(output,
            "%-24s attempted=%llu completed=%llu dropped=%llu "
            "p50=%.3fms p95=%.3fms p99=%.3fms p99.9=%.3fms max=%.3fms\n",
            benchmark_name, (unsigned long long)outcomes->attempted,
            (unsigned long long)outcomes->completed,
            (unsigned long long)outcomes->dropped, latency.p50_ns / 1000000.0,
            latency.p95_ns / 1000000.0, latency.p99_ns / 1000000.0,
            latency.p999_ns / 1000000.0, latency.maximum_ns / 1000000.0);
}
