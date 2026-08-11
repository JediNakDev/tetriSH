#include "baseline_comparison.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

static const char *const metric_names[BENCHMARK_BASELINE_METRIC_COUNT] = {
    "throughput_per_second", "p50_latency_ns",
    "p99_latency_ns",        "p99.9_latency_ns",
    "maximum_latency_ns",    "drops",
    "peak_memory_bytes",     "cpu_ns",
    "context_switches",      "recovery_duration_ns",
};

const char *benchmark_baseline_metric_name(benchmark_baseline_metric_t metric)
{
    return metric < BENCHMARK_BASELINE_METRIC_COUNT ? metric_names[metric]
                                                    : NULL;
}

static int compare_double(const void *left, const void *right)
{
    double left_value = *(const double *)left;
    double right_value = *(const double *)right;

    return left_value < right_value ? -1 : left_value > right_value;
}

static int valid_run(const benchmark_baseline_run_t *run,
                     const benchmark_baseline_identity_t *identity)
{
    if (run == NULL || run->identity.environment_key == NULL ||
        run->identity.configuration_key == NULL ||
        run->identity.environment_key[0] == '\0' ||
        run->identity.configuration_key[0] == '\0' ||
        strcmp(run->identity.environment_key, identity->environment_key) != 0 ||
        strcmp(run->identity.configuration_key, identity->configuration_key) !=
            0)
        return -1;
    for (size_t metric = 0; metric < BENCHMARK_BASELINE_METRIC_COUNT; metric++)
        if (!isfinite(run->values[metric]) || run->values[metric] < 0)
            return -1;
    return 0;
}

static int validate_set(const benchmark_baseline_run_t *runs, size_t count,
                        benchmark_baseline_identity_t *identity)
{
    if (runs == NULL || count == 0)
        return -1;
    *identity = runs[0].identity;
    for (size_t i = 0; i < count; i++)
        if (valid_run(&runs[i], identity) != 0)
            return -1;
    return 0;
}

static int summarize(const benchmark_baseline_run_t *runs, size_t count,
                     benchmark_baseline_metric_t metric, double *median,
                     double *standard_deviation)
{
    double *ordered;
    double mean = 0;
    double variance = 0;

    if (count > SIZE_MAX / sizeof *ordered)
        return -1;
    ordered = malloc(count * sizeof *ordered);
    if (ordered == NULL)
        return -1;

    for (size_t i = 0; i < count; i++)
    {
        ordered[i] = runs[i].values[metric];
        mean += ordered[i];
    }
    qsort(ordered, count, sizeof ordered[0], compare_double);
    *median = count % 2 == 0 ? (ordered[count / 2 - 1] + ordered[count / 2]) / 2
                             : ordered[count / 2];
    mean /= count;
    for (size_t i = 0; i < count; i++)
    {
        double difference = runs[i].values[metric] - mean;
        variance += difference * difference;
    }
    *standard_deviation = sqrt(variance / count);
    free(ordered);
    return 0;
}

static int worsened(benchmark_baseline_metric_t metric, double delta)
{
    return metric == BENCHMARK_BASELINE_THROUGHPUT ? delta < 0 : delta > 0;
}

int benchmark_baseline_compare(const benchmark_baseline_run_t *baseline,
                               size_t baseline_count,
                               const benchmark_baseline_run_t *candidate,
                               size_t candidate_count,
                               const benchmark_baseline_budget_t *budgets,
                               benchmark_baseline_comparison_t *comparison)
{
    benchmark_baseline_identity_t baseline_identity;
    benchmark_baseline_identity_t candidate_identity;

    if (comparison == NULL ||
        validate_set(baseline, baseline_count, &baseline_identity) != 0 ||
        validate_set(candidate, candidate_count, &candidate_identity) != 0 ||
        strcmp(baseline_identity.environment_key,
               candidate_identity.environment_key) != 0 ||
        strcmp(baseline_identity.configuration_key,
               candidate_identity.configuration_key) != 0)
        return -1;
    memset(comparison, 0, sizeof *comparison);
    for (size_t metric = 0; metric < BENCHMARK_BASELINE_METRIC_COUNT; metric++)
    {
        benchmark_baseline_metric_comparison_t *entry =
            &comparison->metrics[metric];

        if (budgets != NULL &&
            (budgets[metric].enabled != 0 && budgets[metric].enabled != 1))
            return -1;
        if (budgets != NULL && budgets[metric].enabled &&
            (!isfinite(budgets[metric].maximum_regression_percentage) ||
             budgets[metric].maximum_regression_percentage < 0))
            return -1;
        if (summarize(baseline, baseline_count,
                      (benchmark_baseline_metric_t)metric,
                      &entry->baseline_median,
                      &entry->baseline_standard_deviation) != 0 ||
            summarize(candidate, candidate_count,
                      (benchmark_baseline_metric_t)metric,
                      &entry->candidate_median,
                      &entry->candidate_standard_deviation) != 0)
            return -1;
        entry->absolute_delta =
            entry->candidate_median - entry->baseline_median;
        if (entry->baseline_median != 0)
        {
            entry->percentage_defined = 1;
            entry->percentage_delta =
                entry->absolute_delta * 100 / entry->baseline_median;
        }
        if (budgets != NULL && budgets[metric].enabled &&
            worsened((benchmark_baseline_metric_t)metric,
                     entry->absolute_delta) &&
            (!entry->percentage_defined ||
             fabs(entry->percentage_delta) >
                 budgets[metric].maximum_regression_percentage))
        {
            entry->exceeds_budget = 1;
            comparison->review_requested = 1;
        }
    }
    return 0;
}

static int write_repetitions(FILE *output, const benchmark_baseline_run_t *runs,
                             size_t count, benchmark_baseline_metric_t metric)
{
    if (fputc('[', output) == EOF)
        return -1;
    for (size_t i = 0; i < count; i++)
    {
        if ((i > 0 && fputc(',', output) == EOF) ||
            fprintf(output, "%.17g", runs[i].values[metric]) < 0)
            return -1;
    }
    return fputc(']', output) == EOF ? -1 : 0;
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

int benchmark_baseline_write_json(
    FILE *output, const benchmark_baseline_run_t *baseline,
    size_t baseline_count, const benchmark_baseline_run_t *candidate,
    size_t candidate_count, const benchmark_baseline_budget_t *budgets,
    const benchmark_baseline_comparison_t *comparison)
{
    benchmark_baseline_comparison_t verified;

    if (output == NULL || comparison == NULL ||
        benchmark_baseline_compare(baseline, baseline_count, candidate,
                                   candidate_count, budgets, &verified) != 0)
        return -1;
    comparison = &verified;
    if (fputs("{\"same_host\":true,\"environment_key\":", output) == EOF ||
        write_json_string(output, baseline[0].identity.environment_key) != 0 ||
        fputs(",\"configuration_key\":", output) == EOF ||
        write_json_string(output, baseline[0].identity.configuration_key) !=
            0 ||
        fprintf(output, ",\"review_requested\":%s,\"metrics\":{",
                comparison->review_requested ? "true" : "false") < 0)
        return -1;
    for (size_t metric = 0; metric < BENCHMARK_BASELINE_METRIC_COUNT; metric++)
    {
        const benchmark_baseline_metric_comparison_t *entry =
            &comparison->metrics[metric];
        double budget = budgets != NULL && budgets[metric].enabled
                            ? budgets[metric].maximum_regression_percentage
                            : -1;

        if ((metric > 0 && fputc(',', output) == EOF) ||
            fprintf(output,
                    "\"%s\":{\"baseline_median\":%.17g,"
                    "\"candidate_median\":%.17g,\"absolute_delta\":%.17g,"
                    "\"percentage_delta\":",
                    metric_names[metric], entry->baseline_median,
                    entry->candidate_median, entry->absolute_delta) < 0)
            return -1;
        if (entry->percentage_defined)
        {
            if (fprintf(output, "%.17g", entry->percentage_delta) < 0)
                return -1;
        }
        else if (fputs("null", output) == EOF)
            return -1;
        if (fprintf(output,
                    ",\"baseline_standard_deviation\":%.17g,"
                    "\"candidate_standard_deviation\":%.17g,"
                    "\"budget_percentage\":",
                    entry->baseline_standard_deviation,
                    entry->candidate_standard_deviation) < 0)
            return -1;
        if (budget >= 0)
        {
            if (fprintf(output, "%.17g", budget) < 0)
                return -1;
        }
        else if (fputs("null", output) == EOF)
            return -1;
        if (fputs(",\"review_requested\":", output) == EOF ||
            fputs(entry->exceeds_budget ? "true" : "false", output) == EOF ||
            fputs(",\"baseline_repetitions\":", output) == EOF ||
            write_repetitions(output, baseline, baseline_count,
                              (benchmark_baseline_metric_t)metric) != 0 ||
            fputs(",\"candidate_repetitions\":", output) == EOF ||
            write_repetitions(output, candidate, candidate_count,
                              (benchmark_baseline_metric_t)metric) != 0 ||
            fputc('}', output) == EOF)
            return -1;
    }
    return fputs("}}\n", output) == EOF || ferror(output) ? -1 : 0;
}
