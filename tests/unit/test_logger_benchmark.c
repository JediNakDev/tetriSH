#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "logger_metrics.h"
#include "libtetrisutil/logmsg.h"
#include "test_output.h"

static int total;
static int failed;

static void check(int condition, const char *message)
{
    test_output_check(&total, &failed, message, condition);
}

static benchmark_logger_sample_t sample(uint64_t attempted, uint64_t accepted,
                                        uint64_t written, uint64_t filtered,
                                        uint64_t p99_ns)
{
    return (benchmark_logger_sample_t){
        .elapsed_ns = UINT64_C(1000000000),
        .attempted_datagrams = attempted,
        .accepted_sends = accepted,
        .written_records = written,
        .filtered_records = filtered,
        .channel_drops = attempted - accepted,
        .bytes = accepted * 64,
        .send_latency = {.count = attempted, .p99_ns = p99_ns},
    };
}

static void test_profiles(void)
{
    size_t count;
    const benchmark_logger_profile_t *profiles =
        benchmark_logger_profiles(&count);
    int saw_system_scale = 0;
    int saw_oversized = 0;
    int saw_paused = 0;

    check(profiles != NULL && count == 13, "all logger profiles are exposed");
    for (size_t i = 0; i < count; i++)
    {
        check(benchmark_logger_profile_validate(&profiles[i]) == 0,
              "published logger profile is valid");
        saw_system_scale |= profiles[i].producers == 0;
        saw_oversized |= profiles[i].record_bytes == LOG_MSG_MAX;
        saw_paused |=
            profiles[i].kind == BENCHMARK_LOGGER_PROFILE_PAUSED_RECEIVER;
    }
    check(saw_system_scale,
          "producer scaling includes a system representative count");
    check(saw_oversized, "record-size profiles include oversized records");
    check(saw_paused, "sink profiles include a paused receiver");
}

static void test_reconciliation(void)
{
    benchmark_logger_sample_t valid = sample(10, 10, 6, 2, 100);

    valid.database_drops = 1;
    valid.database_errors = 1;
    check(benchmark_logger_sample_validate(&valid) == 0,
          "accepted sends reconcile with persisted filtered and database "
          "outcomes");
    valid.channel_drops++;
    check(benchmark_logger_sample_validate(&valid) == -1,
          "channel drops must reconcile with attempted sends");
    valid = sample(10, 10, 8, 2, 100);
    valid.send_latency.count--;
    check(benchmark_logger_sample_validate(&valid) == -1,
          "every attempted send has an immediate-send latency result");
    valid = sample(10, 10, 8, 2, 100);
    valid.database_drops = 1;
    check(benchmark_logger_sample_validate(&valid) == -1,
          "unclassified accepted records are rejected");

    benchmark_logger_profile_t invalid_profile = {
        .name = "invalid",
        .kind = (benchmark_logger_profile_kind_t)-1,
        .producers = 1,
        .record_bytes = 64,
    };
    check(benchmark_logger_profile_validate(&invalid_profile) == -1,
          "negative profile kinds are rejected");
}

static void test_knee_detection(void)
{
    benchmark_logger_sample_t sweep[] = {
        sample(10, 10, 10, 0, 100),
        sample(20, 20, 20, 0, 120),
        sample(40, 20, 20, 0, 130),
    };
    benchmark_logger_knee_t knee;

    check(benchmark_logger_find_knee(sweep, 3, &knee) == 0,
          "logger sweep analysis completes");
    check(knee.found && knee.sample_index == 2 &&
              (knee.evidence & BENCHMARK_LOGGER_KNEE_CHANNEL_DROPS) != 0,
          "send rejection identifies the overload knee");
    sweep[2] = sample(40, 40, 20, 20, 240);
    check(benchmark_logger_find_knee(sweep, 3, &knee) == 0 &&
              (knee.evidence & BENCHMARK_LOGGER_KNEE_WRITTEN_THROUGHPUT) != 0 &&
              (knee.evidence & BENCHMARK_LOGGER_KNEE_SEND_LATENCY) != 0,
          "throughput plateau and p99 growth identify the overload knee");
}

static void test_json_report(void)
{
    benchmark_logger_sample_t samples[] = {
        sample(10, 10, 10, 0, 100),
        sample(20, 20, 20, 0, 120),
    };
    const benchmark_logger_profile_t *profiles =
        benchmark_logger_profiles(NULL);
    benchmark_logger_knee_t knee = {0};
    benchmark_logger_profile_t escaped = profiles[0];
    FILE *stream = tmpfile();
    FILE *parser;
    char output[4096] = {0};

    check(stream != NULL, "temporary logger report opens");
    if (stream == NULL)
        return;
    check(benchmark_logger_write_json(stream, &profiles[0], samples, 2,
                                      &knee) == 0,
          "logger report writes reconciled samples");
    rewind(stream);
    (void)fread(output, 1, sizeof output - 1, stream);
    fclose(stream);
    check(strstr(output, "\"channel_drops\":0") != NULL &&
              strstr(output, "\"p99_send_latency_ns\":120") != NULL,
          "report keeps drop and producer-latency metrics separate");

    escaped.name = "producer\\\"scale";

    parser = popen("python3 -c 'import json,sys; json.load(sys.stdin)'", "w");
    check(parser != NULL, "independent JSON parser starts");
    if (parser != NULL)
    {
        check(benchmark_logger_write_json(parser, &escaped, samples, 2,
                                          &knee) == 0,
              "escaped profile streams to independent parser");
        check(pclose(parser) == 0,
              "logger report escapes caller-supplied profile names");
    }
}

int main(void)
{
    test_output_begin("logger benchmark metrics");
    test_profiles();
    test_reconciliation();
    test_knee_detection();
    test_json_report();
    test_output_summary(total, failed, 0);
    return failed == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
