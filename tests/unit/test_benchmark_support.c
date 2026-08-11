#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "benchmark.h"
#include "test_output.h"

static int total;
static int failed;

static void check(int condition, const char *message)
{
    test_output_check(&total, &failed, message, condition);
}

static void test_known_samples(void)
{
    benchmark_histogram_bin_t storage[8];
    benchmark_histogram_t histogram;
    benchmark_latency_summary_t summary;
    const uint64_t samples[] = {10, 20, 20, 30, 40, 50, 60, 100};

    benchmark_histogram_init(&histogram, storage, 8);
    for (size_t i = 0; i < sizeof samples / sizeof samples[0]; i++)
        check(benchmark_histogram_record(&histogram, samples[i]) == 0,
              "known sample is admitted");

    check(benchmark_histogram_summarize(&histogram, &summary) == 0,
          "known samples summarize");
    check(summary.count == 8, "count is exact");
    check(summary.minimum_ns == 10, "minimum is exact");
    check(summary.p50_ns == 30, "p50 uses nearest rank");
    check(summary.p95_ns == 100, "p95 uses nearest rank");
    check(summary.p99_ns == 100, "p99 uses nearest rank");
    check(summary.p999_ns == 100, "p99.9 uses nearest rank");
    check(summary.maximum_ns == 100, "maximum is exact");
    check(summary.mean_ns == 41.25, "mean is exact");
    check(summary.standard_deviation_ns > 27.128 &&
              summary.standard_deviation_ns < 27.129,
          "population standard deviation is exact");
    check(histogram.used == 7 && histogram.bins[1].value_ns == 20 &&
              histogram.bins[1].count == 2,
          "raw value-count bins retain the samples");
}

static void test_bounded_histogram(void)
{
    benchmark_histogram_bin_t storage[2];
    benchmark_histogram_t histogram;

    benchmark_histogram_init(&histogram, storage, 2);
    check(benchmark_histogram_record(&histogram, 10) == 0,
          "first distinct bin fits");
    check(benchmark_histogram_record(&histogram, 20) == 0,
          "second distinct bin fits");
    check(benchmark_histogram_record(&histogram, 10) == 0,
          "existing bin remains countable at capacity");
    check(benchmark_histogram_record(&histogram, 30) == -1,
          "new values fail explicitly at capacity");
    check(histogram.count == 3, "rejected values do not corrupt the summary");
}

static void test_outcomes(void)
{
    benchmark_outcomes_t outcomes = {
        .attempted = 21,
        .admitted = 17,
        .completed = 10,
        .failed = 2,
        .timed_out = 1,
        .disconnected = 1,
        .dropped = 4,
        .pending = 3,
    };

    check(benchmark_outcomes_reconcile(&outcomes) == 0,
          "synthetic outcomes reconcile exactly");
    outcomes.pending--;
    check(benchmark_outcomes_reconcile(&outcomes) == -1,
          "missing outcomes are rejected");
}

typedef struct
{
    unsigned warmups;
    unsigned measurements;
} phase_counts_t;

static int count_phase(benchmark_phase_t phase, unsigned repetition,
                       uint64_t duration_ns, void *context)
{
    phase_counts_t *counts = context;
    (void)repetition;
    if (duration_ns == 0)
        return -1;
    if (phase == BENCHMARK_PHASE_WARMUP)
        counts->warmups++;
    else
        counts->measurements++;
    return 0;
}

static void test_profile_control(void)
{
    benchmark_profile_t profile = {
        .name = "short",
        .warmup_ns = 1,
        .measurement_ns = 1,
        .repetitions = 5,
    };
    phase_counts_t counts = {0};

    check(benchmark_profile_validate(&profile) == 0,
          "five-repetition short profile is valid");
    check(benchmark_run_profile(&profile, count_phase, &counts) == 0,
          "profile runner completes");
    check(counts.warmups == 5 && counts.measurements == 5,
          "warm-up and measurement are separate for every repetition");
    profile.repetitions = 4;
    check(benchmark_profile_validate(&profile) == -1,
          "short profiles require five repetitions");
    profile.endurance = 1;
    profile.repetitions = 1;
    check(benchmark_profile_validate(&profile) == 0,
          "endurance profiles may run once");
}

static void test_json_output(void)
{
    benchmark_histogram_bin_t storage[2];
    benchmark_histogram_t histogram;
    benchmark_outcomes_t outcomes = {
        .attempted = 2,
        .admitted = 2,
        .completed = 2,
    };
    benchmark_environment_t environment = {0};
    FILE *stream = tmpfile();
    FILE *parser;
    char output[8192];
    size_t length;

    strcpy(environment.host, "test-host");
    strcpy(environment.os, "test-os");
    strcpy(environment.cpu, "test-cpu");
    strcpy(environment.memory, "1024");
    strcpy(environment.compiler, "test-cc");
    strcpy(environment.flags, "-O2");
    strcpy(environment.openssl, "test-ssl");
    strcpy(environment.java, "test-java");
    strcpy(environment.git_revision, "0123456789abcdef");
    environment.git_dirty = 1;
    benchmark_histogram_init(&histogram, storage, 2);
    benchmark_histogram_record(&histogram, 10);
    benchmark_histogram_record(&histogram, 20);

    check(stream != NULL, "temporary result file opens");
    check(benchmark_write_json(stream, "synthetic\"run", "{\"clients\":2}", 123,
                               &environment, &outcomes, &histogram) == 0,
          "machine-readable result writes");
    rewind(stream);
    length = fread(output, 1, sizeof output - 1, stream);
    output[length] = '\0';
    fclose(stream);

    check(strstr(output, "\"schema_version\":\"1.0.0\"") != NULL,
          "schema is versioned");
    check(strstr(output, "\"name\":\"synthetic\\\"run\"") != NULL,
          "JSON strings are escaped");
    check(strstr(output, "\"p99.9\":20") != NULL,
          "required latency fields are emitted");
    check(strstr(output, "\"bins\":[[10,1],[20,1]]") != NULL,
          "auditable raw histogram is emitted");
    check(strstr(output, "\"configuration\":{\"clients\":2}") != NULL,
          "configuration is structured JSON");
    check(strstr(output, "\"dirty\":true") != NULL, "dirty state is emitted");

    parser = popen("python3 -c 'import json,sys; json.load(sys.stdin)'", "w");
    check(parser != NULL, "JSON parser starts");
    if (parser != NULL)
    {
        check(benchmark_write_json(parser, "synthetic\"run", "{\"clients\":2}",
                                   123, &environment, &outcomes,
                                   &histogram) == 0,
              "result streams to an independent parser");
        check(pclose(parser) == 0, "result is valid JSON");
    }
}

static void test_clock(void)
{
    uint64_t first = benchmark_monotonic_now_ns();
    uint64_t second = benchmark_monotonic_now_ns();
    check(first > 0 && second >= first, "monotonic clock never moves backward");
}

static void test_environment_and_overhead(void)
{
    benchmark_environment_t environment;
    benchmark_instrumentation_overhead_t overhead;

    check(benchmark_environment_capture(&environment) == 0,
          "environment capture completes");
    check(environment.host[0] != '\0' && environment.os[0] != '\0' &&
              environment.cpu[0] != '\0' && environment.memory[0] != '\0' &&
              environment.compiler[0] != '\0' &&
              environment.openssl[0] != '\0' && environment.java[0] != '\0' &&
              environment.git_revision[0] != '\0',
          "required environment fields are captured");
    check(benchmark_measure_instrumentation_overhead(10000, &overhead) == 0,
          "enabled and disabled instrumentation runs are measurable");
    check(overhead.iterations == 10000 && overhead.disabled_duration_ns > 0 &&
              overhead.enabled_duration_ns > 0,
          "overhead result retains both durations");
}

int main(void)
{
    test_output_begin("benchmark support");
    test_known_samples();
    test_bounded_histogram();
    test_outcomes();
    test_profile_control();
    test_json_output();
    test_clock();
    test_environment_and_overhead();
    test_output_summary(total, failed, 0);
    return failed == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
