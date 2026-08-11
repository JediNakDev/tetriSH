#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "socketrunner.h"
#include "test_output.h"

static int total;
static int failed;

static void check(int condition, const char *message)
{
    test_output_check(&total, &failed, message, condition);
}

static benchmark_socketrunner_profile_t profile(void)
{
    return (benchmark_socketrunner_profile_t){
        .concurrent_clients = 16,
        .configured_max_clients = 254,
        .payload_bytes = 128,
        .payload = BENCHMARK_SOCKETRUNNER_PAYLOAD_AUTHENTICATION,
        .statement = BENCHMARK_SOCKETRUNNER_STATEMENT_REGISTRATION,
        .observable_phases = BENCHMARK_SOCKETRUNNER_TOTAL_OBSERVABLE,
    };
}

static benchmark_socketrunner_timing_t timing(uint64_t total_ns)
{
    return (benchmark_socketrunner_timing_t){
        .connect_ns = 1,
        .readiness_ns = 2,
        .request_write_ns = 3,
        .response_wait_read_ns = 4,
        .total_ns = total_ns,
    };
}

static void test_outcomes_and_contention(void)
{
    benchmark_histogram_bin_t bins[BENCHMARK_SOCKETRUNNER_LATENCY_COUNT][8];
    benchmark_socketrunner_result_t result;
    benchmark_socketrunner_profile_t configured = profile();
    benchmark_socketrunner_timing_t measured = timing(100);

    benchmark_socketrunner_result_init(&result, &configured, &bins[0][0], 8);
    check(benchmark_socketrunner_record_response(&result, DB_OK, &measured,
                                                 1) == 0 &&
              benchmark_socketrunner_record_response(&result, DB_RETRY,
                                                     &measured, 0) == 0 &&
              benchmark_socketrunner_record_response(&result, DB_ERROR,
                                                     &measured, 0) == 0 &&
              benchmark_socketrunner_record_response(&result, DB_TIMEOUT,
                                                     &measured, 0) == 0 &&
              benchmark_socketrunner_record_response(&result, DB_IO, &measured,
                                                     0) == 0,
          "SocketRunner records every public terminal status");
    check(result.outcomes.attempted == 5 && result.outcomes.admitted == 5 &&
              result.outcomes.completed == 1 && result.outcomes.failed == 2 &&
              result.outcomes.timed_out == 1 &&
              result.outcomes.disconnected == 1 &&
              result.successful_commits == 1 && result.retries == 1 &&
              result.rejections == 1,
          "contention commits retries and terminal outcomes remain distinct");
    check(benchmark_socketrunner_result_validate(&result) == 0,
          "SocketRunner outcomes reconcile and retain total latency");
}

static void test_observable_phase_contract(void)
{
    benchmark_histogram_bin_t bins[BENCHMARK_SOCKETRUNNER_LATENCY_COUNT][4];
    benchmark_socketrunner_result_t result;
    benchmark_socketrunner_profile_t configured = profile();
    benchmark_socketrunner_timing_t measured = timing(100);

    configured.observable_phases |=
        BENCHMARK_SOCKETRUNNER_PHASE(BENCHMARK_SOCKETRUNNER_CONNECT_LATENCY);
    benchmark_socketrunner_result_init(&result, &configured, &bins[0][0], 4);
    check(
        benchmark_socketrunner_record_response(&result, DB_OK, &measured, 0) ==
                0 &&
            result.latency[BENCHMARK_SOCKETRUNNER_CONNECT_LATENCY].count == 1 &&
            result.latency[BENCHMARK_SOCKETRUNNER_TOTAL_LATENCY].count == 1 &&
            result.latency[BENCHMARK_SOCKETRUNNER_REQUEST_WRITE_LATENCY]
                    .count == 0,
        "only production-observable phases receive distributions");
    check(benchmark_socketrunner_record_response(&result, DB_RETRY, &measured,
                                                 1) == -1,
          "a retry cannot be recorded as a successful commit");
}

static void test_report(void)
{
    benchmark_histogram_bin_t bins[BENCHMARK_SOCKETRUNNER_LATENCY_COUNT][4];
    benchmark_socketrunner_result_t result;
    benchmark_socketrunner_profile_t configured = profile();
    benchmark_socketrunner_timing_t measured = timing(100);
    FILE *stream = tmpfile();
    FILE *parser;
    char output[8192];
    size_t length;

    benchmark_socketrunner_result_init(&result, &configured, &bins[0][0], 4);
    benchmark_socketrunner_record_response(&result, DB_OK, &measured, 1);
    benchmark_socketrunner_record_response(&result, DB_TIMEOUT, &measured, 0);
    result.resources.resident_memory_bytes = 4096;
    check(stream != NULL, "temporary SocketRunner report opens");
    if (stream == NULL)
        return;
    check(benchmark_socketrunner_write_json(stream, &result, 1000) == 0,
          "SocketRunner report writes");
    rewind(stream);
    length = fread(output, 1, sizeof output - 1, stream);
    output[length] = '\0';
    fclose(stream);
    check(strstr(output, "\"shared Unix stream service") != NULL &&
              strstr(output, "\"folded_into_total\":true") != NULL &&
              strstr(output, "\"successful_commits\":1") != NULL &&
              strstr(output, "\"timed_out\":1") != NULL &&
              strstr(output, "\"p99\":100") != NULL,
          "report labels ownership and unobservable phases without hiding "
          "contention");
    parser = popen("python3 -c 'import json,sys; json.load(sys.stdin)'", "w");
    check(parser != NULL, "independent JSON parser starts");
    if (parser != NULL)
    {
        check(benchmark_socketrunner_write_json(parser, &result, 1000) == 0,
              "SocketRunner report streams to independent parser");
        check(pclose(parser) == 0, "SocketRunner report is valid JSON");
    }
}

static void test_profile_validation(void)
{
    benchmark_socketrunner_profile_t configured = profile();

    configured.concurrent_clients = 3;
    check(benchmark_socketrunner_profile_validate(&configured) == -1,
          "unsupported concurrency is rejected");
    configured = profile();
    configured.observable_phases = 0;
    check(benchmark_socketrunner_profile_validate(&configured) == -1,
          "total round-trip latency is mandatory");
    configured = profile();
    configured.concurrent_clients = 254;
    check(benchmark_socketrunner_profile_validate(&configured) == 0,
          "configured maximum concurrency is included in the sweep");
}

static void test_histogram_recording_is_atomic(void)
{
    benchmark_histogram_bin_t bins[BENCHMARK_SOCKETRUNNER_LATENCY_COUNT][1];
    benchmark_socketrunner_result_t result;
    benchmark_socketrunner_profile_t configured = profile();
    benchmark_socketrunner_timing_t first = timing(100);
    benchmark_socketrunner_timing_t second = timing(200);

    configured.observable_phases |=
        BENCHMARK_SOCKETRUNNER_PHASE(BENCHMARK_SOCKETRUNNER_CONNECT_LATENCY);
    benchmark_socketrunner_result_init(&result, &configured, &bins[0][0], 1);
    check(benchmark_socketrunner_record_response(&result, DB_OK, &first, 0) ==
              0,
          "first bounded multi-phase sample records");
    check(benchmark_socketrunner_record_response(&result, DB_OK, &second, 0) ==
                  -1 &&
              result.latency[BENCHMARK_SOCKETRUNNER_CONNECT_LATENCY].count ==
                  1 &&
              result.latency[BENCHMARK_SOCKETRUNNER_TOTAL_LATENCY].count == 1 &&
              result.outcomes.attempted == 1,
          "late histogram capacity failure leaves every phase unchanged");
}

int main(void)
{
    test_output_begin("SocketRunner benchmark");
    test_outcomes_and_contention();
    test_observable_phase_contract();
    test_report();
    test_profile_validation();
    test_histogram_recording_is_atomic();
    test_output_summary(total, failed, 0);
    return failed == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
