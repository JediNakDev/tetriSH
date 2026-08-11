#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "piperunner.h"
#include "test_output.h"

static int total;
static int failed;

static void check(int condition, const char *message)
{
    test_output_check(&total, &failed, message, condition);
}

static benchmark_piperunner_profile_t profile(void)
{
    return (benchmark_piperunner_profile_t){
        .producer_threads = 4,
        .queue_capacity = 3,
        .statement_bytes = 128,
        .child_service_time_ns = 2000000,
        .child_available = 1,
    };
}

static void test_admission_and_execution_are_separate(void)
{
    benchmark_histogram_bin_t bins[4];
    benchmark_piperunner_result_t result;
    benchmark_piperunner_profile_t configured = profile();

    benchmark_piperunner_result_init(&result, &configured, bins, 4);
    check(benchmark_piperunner_record_admission(
              &result, BENCHMARK_PIPERUNNER_ADMITTED, 10, 1) == 0 &&
              benchmark_piperunner_record_admission(
                  &result, BENCHMARK_PIPERUNNER_ADMITTED, 20, 2) == 0 &&
              benchmark_piperunner_record_admission(
                  &result, BENCHMARK_PIPERUNNER_REJECTED, 0, 3) == 0,
          "enqueue accepts and rejects independently of execution");
    check(result.outcomes.attempted == 3 && result.outcomes.admitted == 2 &&
              result.outcomes.pending == 2 && result.outcomes.dropped == 1 &&
              result.admission_latency.count == 2 &&
              result.queue_high_water_mark == 3,
          "admission outcomes and queue high-water mark are exact");
    check(benchmark_piperunner_record_completion(
              &result, BENCHMARK_PIPERUNNER_COMPLETED) == 0 &&
              benchmark_piperunner_record_completion(
                  &result, BENCHMARK_PIPERUNNER_ERROR) == 0 &&
              benchmark_piperunner_result_validate(&result) == 0,
          "completion outcomes reconcile separately from accepted work");
}

static void test_shutdown_drain(void)
{
    benchmark_histogram_bin_t bins[4];
    benchmark_piperunner_result_t result;
    benchmark_piperunner_profile_t configured = profile();

    benchmark_piperunner_result_init(&result, &configured, bins, 4);
    check(benchmark_piperunner_record_admission(
              &result, BENCHMARK_PIPERUNNER_ADMITTED, 10, 2) == 0 &&
              benchmark_piperunner_record_admission(
                  &result, BENCHMARK_PIPERUNNER_ADMITTED, 12, 3) == 0 &&
              benchmark_piperunner_begin_shutdown(&result, 2) == 0,
          "shutdown captures the queue occupancy and admission cutoff");
    check(benchmark_piperunner_record_admission(
              &result, BENCHMARK_PIPERUNNER_REJECTED, 0, 0) == -1,
          "admission stops at the shutdown cutoff");
    check(benchmark_piperunner_record_completion(
              &result, BENCHMARK_PIPERUNNER_COMPLETED) == 0 &&
              benchmark_piperunner_record_completion(
                  &result, BENCHMARK_PIPERUNNER_ERROR) == 0 &&
              benchmark_piperunner_finish_shutdown(&result, 50) == 0 &&
              result.admission_cutoff == 2 && result.occupancy_at_stop == 2 &&
              result.work_drained == 2,
          "shutdown drain reports final reconciled counters");
}

static void test_report(void)
{
    benchmark_histogram_bin_t bins[4];
    benchmark_piperunner_result_t result;
    benchmark_piperunner_profile_t configured = profile();
    FILE *stream = tmpfile();
    FILE *parser;
    char output[4096];
    size_t length;

    benchmark_piperunner_result_init(&result, &configured, bins, 4);
    benchmark_piperunner_record_admission(&result,
                                          BENCHMARK_PIPERUNNER_ADMITTED, 10, 1);
    benchmark_piperunner_record_admission(&result,
                                          BENCHMARK_PIPERUNNER_REJECTED, 0, 3);
    benchmark_piperunner_begin_shutdown(&result, 1);
    benchmark_piperunner_record_completion(&result,
                                           BENCHMARK_PIPERUNNER_COMPLETED);
    benchmark_piperunner_finish_shutdown(&result, 100);
    result.resources.resident_memory_bytes = 4096;
    check(stream != NULL, "temporary PipeRunner report opens");
    if (stream == NULL)
        return;
    check(benchmark_piperunner_write_json(stream, &result, 1000) == 0,
          "PipeRunner report writes");
    rewind(stream);
    length = fread(output, 1, sizeof output - 1, stream);
    output[length] = '\0';
    fclose(stream);
    check(strstr(output, "\"admission\":{") != NULL &&
              strstr(output, "\"execution\":{") != NULL &&
              strstr(output, "\"child_service_time_ns\":2000000") != NULL &&
              strstr(output, "\"queue_capacity\":3") != NULL,
          "report distinguishes queueing from child execution and records "
          "profile");
    parser = popen("python3 -c 'import json,sys; json.load(sys.stdin)'", "w");
    check(parser != NULL, "independent JSON parser starts");
    if (parser != NULL)
    {
        check(benchmark_piperunner_write_json(parser, &result, 1000) == 0,
              "report streams to independent parser");
        check(pclose(parser) == 0, "PipeRunner report is valid JSON");
    }
}

static void test_invalid_inputs(void)
{
    benchmark_piperunner_profile_t configured = profile();
    benchmark_histogram_bin_t bins[1];
    benchmark_piperunner_result_t result;

    configured.queue_capacity = 0;
    check(benchmark_piperunner_profile_validate(&configured) == -1,
          "zero queue capacity is rejected");
    configured = profile();
    benchmark_piperunner_result_init(&result, &configured, bins, 1);
    check(benchmark_piperunner_record_admission(
              &result, (benchmark_piperunner_admission_t)-1, 1, 1) == -1,
          "negative admission outcomes are rejected");
    check(benchmark_piperunner_record_completion(
              &result, (benchmark_piperunner_completion_t)-1) == -1,
          "negative completion outcomes are rejected");
    check(benchmark_piperunner_record_admission(
              &result, BENCHMARK_PIPERUNNER_ADMITTED, 1, 4) == -1,
          "queue occupancy above capacity is rejected");
    check(benchmark_piperunner_record_admission(
              &result, BENCHMARK_PIPERUNNER_ADMITTED, 1, 1) == 0 &&
              benchmark_piperunner_record_admission(
                  &result, BENCHMARK_PIPERUNNER_ADMITTED, 2, 2) == -1 &&
              result.outcomes.attempted == 1 &&
              benchmark_piperunner_record_completion(
                  &result, BENCHMARK_PIPERUNNER_COMPLETED) == 0 &&
              benchmark_piperunner_result_validate(&result) == 0,
          "histogram capacity rejection cannot corrupt outcome reconciliation");
}

int main(void)
{
    test_output_begin("PipeRunner benchmark");
    test_admission_and_execution_are_separate();
    test_shutdown_drain();
    test_report();
    test_invalid_inputs();
    test_output_summary(total, failed, 0);
    return failed == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
