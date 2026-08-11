#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "auth_metrics.h"
#include "test_output.h"

static int total;
static int failed;

static void check(int condition, const char *message)
{
    test_output_check(&total, &failed, message, condition);
}

static benchmark_auth_profile_t profile(benchmark_auth_operation_t operation,
                                        benchmark_auth_workload_t workload,
                                        unsigned clients)
{
    return (benchmark_auth_profile_t){
        .operation = operation,
        .workload = workload,
        .clients = clients,
        .pbkdf2_iterations = 600000,
        .jwt_ttl_seconds = 604800,
        .jwt_algorithm = "HS256",
    };
}

static benchmark_auth_result_t result(uint64_t attempted, uint64_t succeeded,
                                      uint64_t rejected, uint64_t timed_out,
                                      uint64_t fell_back)
{
    return (benchmark_auth_result_t){
        .cold_setup_duration_ns = 100,
        .outcomes =
            {
                .attempted = attempted,
                .succeeded = succeeded,
                .rejected = rejected,
                .timed_out = timed_out,
                .fell_back = fell_back,
            },
        .operation_latency = {.count = attempted, .p50_ns = 10, .p99_ns = 20},
        .security_phase_latency = {.count = attempted,
                                   .p50_ns = 2,
                                   .p99_ns = 4},
        .password_hash_phase_latency = {.count = attempted,
                                        .p50_ns = 5,
                                        .p99_ns = 9},
        .database_phase_latency = {.count = attempted,
                                   .p50_ns = 1,
                                   .p99_ns = 3},
        .token_phase_latency = {.count = attempted, .p50_ns = 1, .p99_ns = 2},
        .maximum_incomplete_sessions = 1,
    };
}

static void test_operation_and_storm_profiles(void)
{
    const unsigned levels[] = {1, 16, 64, 128, 254};

    for (int operation = BENCHMARK_AUTH_SECURE_HANDSHAKE;
         operation <= BENCHMARK_AUTH_DATABASE_UNAVAILABLE_FALLBACK; operation++)
    {
        check(benchmark_auth_operation_name(
                  (benchmark_auth_operation_t)operation) != NULL,
              "authentication operation has a stable result name");
        for (size_t i = 0; i < sizeof levels / sizeof levels[0]; i++)
        {
            benchmark_auth_profile_t storm =
                profile((benchmark_auth_operation_t)operation,
                        BENCHMARK_AUTH_VALID_WORKLOAD, levels[i]);

            check(benchmark_auth_profile_validate(&storm) == 0,
                  "authentication concurrency level is valid");
        }
    }
    benchmark_auth_profile_t invalid_storm = profile(
        BENCHMARK_AUTH_JWT_VERIFY, BENCHMARK_AUTH_INVALID_WORKLOAD, 254);

    check(benchmark_auth_profile_validate(&invalid_storm) == 0,
          "invalid storm has an independent workload profile");
    check(benchmark_auth_operation_name((benchmark_auth_operation_t)-1) == NULL,
          "invalid authentication operation is rejected");
}

static void test_reconciliation(void)
{
    benchmark_auth_profile_t valid_profile =
        profile(BENCHMARK_AUTH_EXISTING_ACCOUNT_LOGIN,
                BENCHMARK_AUTH_VALID_WORKLOAD, 16);
    benchmark_auth_result_t valid = result(10, 6, 2, 1, 1);

    check(benchmark_auth_result_validate(&valid_profile, &valid) == 0,
          "success rejection timeout and fallback reconcile exactly");
    valid.outcomes.fell_back--;
    check(benchmark_auth_result_validate(&valid_profile, &valid) == -1,
          "unreconciled auth outcomes are rejected");
    valid = result(10, 6, 2, 1, 1);
    valid.operation_latency.count--;
    check(benchmark_auth_result_validate(&valid_profile, &valid) == -1,
          "each operation result has one warm latency sample");
    valid = result(10, 6, 2, 1, 1);
    valid.maximum_incomplete_sessions = 17;
    check(benchmark_auth_result_validate(&valid_profile, &valid) == -1,
          "incomplete sessions cannot exceed configured concurrency");
    valid = result(0, 0, 0, 0, 0);
    check(benchmark_auth_result_validate(&valid_profile, &valid) == -1,
          "empty operation result is not a benchmark measurement");
}

static void test_json_report(void)
{
    benchmark_auth_profile_t auth_profile =
        profile(BENCHMARK_AUTH_JWT_VERIFY, BENCHMARK_AUTH_INVALID_WORKLOAD, 64);
    benchmark_auth_result_t auth_result = result(4, 0, 4, 0, 0);
    FILE *stream = tmpfile();
    FILE *parser;
    char output[4096] = {0};

    check(stream != NULL, "temporary auth report opens");
    if (stream == NULL)
        return;
    check(benchmark_auth_write_json(stream, &auth_profile, &auth_result) == 0,
          "auth report writes a single workload distribution");
    rewind(stream);
    (void)fread(output, 1, sizeof output - 1, stream);
    fclose(stream);
    check(strstr(output, "\"workload\":\"invalid\"") != NULL &&
              strstr(output, "\"password_hash_phase\"") != NULL &&
              strstr(output, "\"completion_fraction\":0") != NULL &&
              strstr(output, "jwt_secret") == NULL,
          "report identifies workload phases without exposing secrets");

    parser = popen("python3 -c 'import json,sys; json.load(sys.stdin)'", "w");
    check(parser != NULL, "independent JSON parser starts");
    if (parser != NULL)
    {
        check(benchmark_auth_write_json(parser, &auth_profile, &auth_result) ==
                  0,
              "auth report streams to independent parser");
        check(pclose(parser) == 0, "auth report is valid JSON");
    }
}

int main(void)
{
    test_output_begin("auth benchmark metrics");
    test_operation_and_storm_profiles();
    test_reconciliation();
    test_json_report();
    test_output_summary(total, failed, 0);
    return failed == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
