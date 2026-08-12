#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "test_output.h"
#include "tick_fanout.h"

static int total;
static int failed;

static void check(int condition, const char *message)
{
    test_output_check(&total, &failed, message, condition);
}

static benchmark_tick_fanout_profile_t profile(unsigned clients,
                                               unsigned slow_readers)
{
    return (benchmark_tick_fanout_profile_t){
        .clients = clients,
        .slow_readers = slow_readers,
        .configured_tick_interval_ms = 100,
        .layout = BENCHMARK_TICK_FANOUT_ONE_LARGE_ROOM,
        .internal_jitter_observable = 1,
    };
}

static benchmark_tick_fanout_client_t client(uint64_t expected,
                                             uint64_t received, uint64_t missed,
                                             uint64_t coalesced)
{
    return (benchmark_tick_fanout_client_t){
        .expected_observation_windows = expected,
        .received_frames = received,
        .missed_observations = missed,
        .coalesced_observations = coalesced,
        .longest_silence_ns = 110,
        .cadence_error = {.count = expected - missed,
                          .p50_ns = 2,
                          .p95_ns = 5,
                          .p99_ns = 8,
                          .p999_ns = 9,
                          .maximum_ns = 10},
    };
}

static void test_synthetic_cadence(void)
{
    check(benchmark_tick_fanout_cadence_error_ns(100, 100) == 0,
          "on-schedule cadence has zero error");
    check(benchmark_tick_fanout_cadence_error_ns(108, 100) == 8 &&
              benchmark_tick_fanout_cadence_error_ns(92, 100) == 8,
          "early and late cadence have symmetric error");
}

static void test_profile_sweep(void)
{
    const unsigned clients[] = {1, 16, 64, 128, 254};
    const unsigned slow_readers[] = {0, 1, 10, 50};

    for (size_t i = 0; i < sizeof clients / sizeof clients[0]; i++)
        for (size_t j = 0; j < sizeof slow_readers / sizeof slow_readers[0];
             j++)
        {
            unsigned slow = slow_readers[j] == 10 ? (clients[i] * 10 + 99) / 100
                            : slow_readers[j] == 50 ? clients[i] / 2
                                                    : slow_readers[j];
            if (slow > clients[i])
                slow = clients[i];
            benchmark_tick_fanout_profile_t sample_profile =
                profile(clients[i], slow);

            check(benchmark_tick_fanout_profile_validate(&sample_profile) == 0,
                  "configured client and slow-reader sweep is valid");
        }
    check(benchmark_tick_fanout_layout_name(
              BENCHMARK_TICK_FANOUT_UNEVEN_TWENTY_ROOMS) != NULL,
          "uneven twenty-room layout is supported");
}

static void test_observation_reconciliation(void)
{
    benchmark_tick_fanout_profile_t sample_profile = profile(1, 0);
    benchmark_tick_fanout_client_t clients[] = {client(10, 7, 2, 1)};
    benchmark_tick_fanout_result_t result = {
        .internal_scheduled_jitter = {.count = 10},
        .expected_ticks = 10,
        .healthy_fanout_completions = 8,
        .clients = clients,
        .client_count = 1,
    };

    check(benchmark_tick_fanout_result_validate(&sample_profile, &result) == 0,
          "observation windows reconcile without equating frames and ticks");
    clients[0].cadence_error.count--;
    check(benchmark_tick_fanout_result_validate(&sample_profile, &result) == -1,
          "each observed window has a cadence sample");
    clients[0] = client(10, 7, 2, 9);
    check(benchmark_tick_fanout_result_validate(&sample_profile, &result) == -1,
          "coalesced observations cannot exceed observed windows");
}

static void test_json_report(void)
{
    benchmark_tick_fanout_profile_t sample_profile = profile(1, 0);
    benchmark_tick_fanout_client_t clients[] = {client(10, 7, 2, 1)};
    benchmark_tick_fanout_result_t result = {
        .internal_scheduled_jitter = {.count = 10,
                                      .p50_ns = 1,
                                      .p95_ns = 2,
                                      .p99_ns = 3,
                                      .p999_ns = 4,
                                      .maximum_ns = 5},
        .expected_ticks = 10,
        .healthy_fanout_completions = 8,
        .clients = clients,
        .client_count = 1,
    };
    FILE *stream = tmpfile();
    FILE *parser;
    char output[4096] = {0};

    check(stream != NULL, "temporary fanout report opens");
    if (stream == NULL)
        return;
    check(benchmark_tick_fanout_write_json(stream, &sample_profile, &result) ==
              0,
          "tick and fanout report writes");
    rewind(stream);
    (void)fread(output, 1, sizeof output - 1, stream);
    fclose(stream);
    check(strstr(output, "\"internal_scheduled_jitter_ns\"") != NULL &&
              strstr(output, "\"received_frames\":7") != NULL &&
              strstr(output, "\"missed_observations\":2") != NULL &&
              strstr(output, "\"frames_per_tick\":") != NULL,
          "report labels scheduler jitter separately from client observations");

    parser = popen("python3 -c 'import json,sys; json.load(sys.stdin)'", "w");
    check(parser != NULL, "independent JSON parser starts");
    if (parser != NULL)
    {
        check(benchmark_tick_fanout_write_json(parser, &sample_profile,
                                               &result) == 0,
              "report streams to independent parser");
        check(pclose(parser) == 0, "tick and fanout report is valid JSON");
    }
}

int main(void)
{
    test_output_begin("tick fanout benchmark");
    test_synthetic_cadence();
    test_profile_sweep();
    test_observation_reconciliation();
    test_json_report();
    test_output_summary(total, failed, 0);
    return failed == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
