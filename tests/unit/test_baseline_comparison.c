#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "baseline_comparison.h"
#include "test_output.h"

static int total;
static int failed;

static void check(int condition, const char *message)
{
    test_output_check(&total, &failed, message, condition);
}

static benchmark_baseline_run_t run(const char *environment,
                                    const char *configuration,
                                    double throughput, double p99, double drops)
{
    benchmark_baseline_run_t result = {
        .identity = {environment, configuration},
        .values = {throughput, 10, p99, p99, p99 + 1, drops, 4096, 200, 8, 50},
    };

    return result;
}

static void test_matching_sets_compare_by_median(void)
{
    benchmark_baseline_run_t baseline[] = {
        run("host-a", "workload-a", 100, 20, 0),
        run("host-a", "workload-a", 110, 30, 0),
        run("host-a", "workload-a", 120, 40, 0),
    };
    benchmark_baseline_run_t candidate[] = {
        run("host-a", "workload-a", 90, 30, 1),
        run("host-a", "workload-a", 100, 40, 1),
        run("host-a", "workload-a", 110, 50, 1),
    };
    benchmark_baseline_budget_t budgets[BENCHMARK_BASELINE_METRIC_COUNT] = {
        [BENCHMARK_BASELINE_THROUGHPUT] = {1, 5},
        [BENCHMARK_BASELINE_P99_LATENCY] = {1, 25},
        [BENCHMARK_BASELINE_DROPS] = {1, 10},
    };
    benchmark_baseline_comparison_t comparison;

    check(benchmark_baseline_compare(baseline, 3, candidate, 3, budgets,
                                     &comparison) == 0,
          "matching same-host result sets compare");
    check(
        comparison.metrics[BENCHMARK_BASELINE_THROUGHPUT].baseline_median ==
                110 &&
            comparison.metrics[BENCHMARK_BASELINE_THROUGHPUT]
                    .candidate_median == 100 &&
            comparison.metrics[BENCHMARK_BASELINE_THROUGHPUT].absolute_delta ==
                -10 &&
            comparison.metrics[BENCHMARK_BASELINE_THROUGHPUT].percentage_delta <
                -9.09,
        "throughput uses the median and reports absolute and percentage delta");
    check(comparison.metrics[BENCHMARK_BASELINE_P99_LATENCY]
                      .baseline_standard_deviation > 8.16 &&
              comparison.metrics[BENCHMARK_BASELINE_P99_LATENCY]
                      .candidate_standard_deviation > 8.16,
          "comparison reports repetition variance");
    check(
        comparison.review_requested &&
            comparison.metrics[BENCHMARK_BASELINE_THROUGHPUT].exceeds_budget &&
            comparison.metrics[BENCHMARK_BASELINE_DROPS].exceeds_budget,
        "configured budgets request review without changing raw repetitions");
}

static void test_mismatches_are_rejected(void)
{
    benchmark_baseline_run_t baseline[] = {
        run("host-a", "workload-a", 1, 1, 0)};
    benchmark_baseline_run_t candidate[] = {
        run("host-b", "workload-a", 1, 1, 0)};
    benchmark_baseline_comparison_t comparison;

    check(benchmark_baseline_compare(baseline, 1, candidate, 1, NULL,
                                     &comparison) == -1,
          "cross-host results cannot silently compare");
    candidate[0].identity.environment_key = "host-a";
    candidate[0].identity.configuration_key = "workload-b";
    check(benchmark_baseline_compare(baseline, 1, candidate, 1, NULL,
                                     &comparison) == -1,
          "different workload keys cannot silently compare");
}

static void test_report_retains_repetitions(void)
{
    benchmark_baseline_run_t baseline[] = {
        run("host-a", "workload-a", 100, 20, 0),
        run("host-a", "workload-a", 110, 30, 0),
    };
    benchmark_baseline_run_t candidate[] = {
        run("host-a", "workload-a", 105, 25, 0),
        run("host-a", "workload-a", 115, 35, 0),
    };
    benchmark_baseline_comparison_t comparison;
    FILE *stream = tmpfile();
    FILE *parser;
    char output[16384];
    size_t length;

    check(benchmark_baseline_compare(baseline, 2, candidate, 2, NULL,
                                     &comparison) == 0,
          "synthetic report comparison completes");
    check(stream != NULL, "temporary comparison report opens");
    if (stream == NULL)
        return;
    check(benchmark_baseline_write_json(stream, baseline, 2, candidate, 2, NULL,
                                        &comparison) == 0,
          "comparison report writes");
    rewind(stream);
    length = fread(output, 1, sizeof output - 1, stream);
    output[length] = '\0';
    fclose(stream);
    check(
        strstr(output, "\"baseline_repetitions\":[100,110]") != NULL &&
            strstr(output, "\"candidate_repetitions\":[105,115]") != NULL &&
            strstr(output, "\"budget_percentage\":null") != NULL,
        "report retains repetitions and explicitly preserves an unset budget");
    parser = popen("python3 -c 'import json,sys; json.load(sys.stdin)'", "w");
    check(parser != NULL, "independent JSON parser starts");
    if (parser != NULL)
    {
        check(benchmark_baseline_write_json(parser, baseline, 2, candidate, 2,
                                            NULL, &comparison) == 0,
              "comparison report streams to independent parser");
        check(pclose(parser) == 0, "comparison report is valid JSON");
    }
}

int main(void)
{
    test_output_begin("benchmark baseline comparison");
    test_matching_sets_compare_by_median();
    test_mismatches_are_rejected();
    test_report_retains_repetitions();
    test_output_summary(total, failed, 0);
    return failed == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
