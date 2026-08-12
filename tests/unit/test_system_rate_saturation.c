#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "rate_saturation.h"
#include "test_output.h"

static int total;
static int failed;

static void check(int condition, const char *message)
{
    test_output_check(&total, &failed, message, condition);
}

static benchmark_system_rate_sample_t
sample(uint64_t attempted, uint64_t completed, uint64_t dropped,
       uint64_t disconnected, uint64_t p99_ns)
{
    return (benchmark_system_rate_sample_t){
        .elapsed_ns = UINT64_C(1000000000),
        .interval_ms = 100,
        .state_frames = completed,
        .outcomes =
            {
                .attempted = attempted,
                .admitted = completed + disconnected,
                .completed = completed,
                .disconnected = disconnected,
                .dropped = dropped,
            },
        .latency = {.count = completed, .p99_ns = p99_ns},
        .status = BENCHMARK_SYSTEM_SAMPLE_COMPLETED,
    };
}

static void test_sample_validation(void)
{
    benchmark_system_rate_sample_t valid = sample(10, 10, 0, 0, 100);

    check(benchmark_system_rate_sample_validate(&valid) == 0,
          "reconciled rate sample is valid");
    valid.outcomes.attempted--;
    check(benchmark_system_rate_sample_validate(&valid) == -1,
          "unreconciled offered work is rejected");
    valid = sample(10, 10, 0, 0, 100);
    valid.elapsed_ns = 0;
    check(benchmark_system_rate_sample_validate(&valid) == -1,
          "zero-duration sample is rejected");
    valid = sample(10, 10, 0, 0, 100);
    valid.latency.count = 0;
    check(benchmark_system_rate_sample_validate(&valid) == -1,
          "completed sample without latency distribution is rejected");
    valid.status = BENCHMARK_SYSTEM_SAMPLE_FAILED;
    check(benchmark_system_rate_sample_validate(&valid) == 0,
          "failed sample without a latency distribution is retained");
}

static void test_knee_detection(void)
{
    benchmark_system_rate_sample_t sweep[] = {
        sample(10, 10, 0, 0, 100),
        sample(20, 20, 0, 0, 120),
        {
            .elapsed_ns = UINT64_C(1000000000),
            .interval_ms = 50,
            .state_frames = 20,
            .outcomes =
                {
                    .attempted = 40,
                    .admitted = 40,
                    .completed = 20,
                    .pending = 20,
                },
            .latency = {.count = 20, .p99_ns = 130},
            .status = BENCHMARK_SYSTEM_SAMPLE_TIMED_OUT,
        },
    };
    benchmark_system_rate_knee_t knee;

    check(benchmark_system_rate_find_knee(sweep, 3, &knee) == 0,
          "sweep analysis completes");
    check(knee.found && knee.sample_index == 2 &&
              knee.evidence == BENCHMARK_SYSTEM_KNEE_THROUGHPUT,
          "throughput plateau identifies observed knee");
    sweep[2] = sample(40, 40, 0, 0, 240);
    check(benchmark_system_rate_find_knee(sweep, 3, &knee) == 0 &&
              knee.evidence == BENCHMARK_SYSTEM_KNEE_TAIL_LATENCY,
          "p99 doubling identifies observed knee");
    sweep[2] = sample(41, 40, 1, 0, 130);
    check(benchmark_system_rate_find_knee(sweep, 3, &knee) == 0 &&
              knee.evidence == BENCHMARK_SYSTEM_KNEE_DROPS,
          "dropped work identifies observed knee");
    sweep[2] = sample(40, 39, 0, 1, 130);
    check(benchmark_system_rate_find_knee(sweep, 3, &knee) == 0 &&
              (knee.evidence & BENCHMARK_SYSTEM_KNEE_DISCONNECTS) != 0,
          "disconnect identifies observed knee");
}

static void test_json_report(void)
{
    benchmark_system_rate_sample_t sweep[] = {
        sample(10, 10, 0, 0, 100),
        sample(20, 20, 0, 0, 120),
    };
    benchmark_system_rate_sample_t minutes[] = {
        sample(100, 100, 0, 0, 150),
        sample(100, 99, 1, 0, 170),
    };
    benchmark_system_rate_knee_t knee = {0};
    FILE *stream = tmpfile();
    FILE *invalid;
    FILE *parser;
    char output[4096];
    size_t length;

    check(benchmark_system_rate_find_knee(sweep, 2, &knee) == 0,
          "non-saturated sweep has no knee");
    minutes[1].status = BENCHMARK_SYSTEM_SAMPLE_FAILED;
    check(stream != NULL, "temporary system report opens");
    if (stream == NULL)
        return;
    check(benchmark_system_rate_write_json(stream, sweep, 2, &knee, minutes,
                                           2) == 0,
          "sweep and every minute window write");
    rewind(stream);
    length = fread(output, 1, sizeof output - 1, stream);
    output[length] = '\0';
    fclose(stream);
    check(strstr(output, "\"sample_index\":null") != NULL,
          "report does not fabricate a capacity knee");
    check(strstr(output, "\"minute_windows\":[") != NULL &&
              strstr(output, "\"status\":\"failed\"") != NULL,
          "report retains continuous minute samples and failed classification");
    check(strstr(output, "\"resident_memory_bytes\":0") != NULL,
          "report contains resource trend fields");
    check(strstr(output, "\"shutdown_duration_ns\":0") != NULL,
          "report contains shutdown duration");

    knee.found = 1;
    invalid = tmpfile();
    check(invalid != NULL && benchmark_system_rate_write_json(
                                 invalid, sweep, 2, &knee, minutes, 2) == -1,
          "report rejects a knee without observed evidence");
    if (invalid != NULL)
        fclose(invalid);
    knee.found = 0;

    parser = popen("python3 -c 'import json,sys; json.load(sys.stdin)'", "w");
    check(parser != NULL, "independent JSON parser starts");
    if (parser != NULL)
    {
        check(benchmark_system_rate_write_json(parser, sweep, 2, &knee, minutes,
                                               2) == 0,
              "report streams to independent parser");
        check(pclose(parser) == 0, "system rate report is valid JSON");
    }
}

int main(void)
{
    test_output_begin("system rate saturation");
    test_sample_validation();
    test_knee_detection();
    test_json_report();
    test_output_summary(total, failed, 0);
    return failed == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
