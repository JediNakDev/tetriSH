#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "battle_royale.h"
#include "test_output.h"

static int total;
static int failed;

static void check(int condition, const char *message)
{
    test_output_check(&total, &failed, message, condition);
}

static benchmark_battle_royale_profile_t profile(void)
{
    return (benchmark_battle_royale_profile_t){
        .active_rooms = 8,
        .supported_max_rooms = 64,
        .concurrent_attackers = 4,
        .burst_size = 32,
        .deterministic_seed = 7,
        .target_mode = BENCHMARK_BATTLE_ROYALE_SIMULTANEOUS_TARGETS,
    };
}

static void test_event_reconciliation(void)
{
    benchmark_histogram_bin_t bins[2][8];
    benchmark_battle_royale_result_t result;
    benchmark_battle_royale_profile_t configured = profile();

    benchmark_battle_royale_result_init(&result, &configured, &bins[0][0], 8);
    check(benchmark_battle_royale_record_offer(
              &result, BENCHMARK_BATTLE_ROYALE_ADMITTED, 2) == 0 &&
              benchmark_battle_royale_record_offer(
                  &result, BENCHMARK_BATTLE_ROYALE_ADMITTED, 4) == 0 &&
              benchmark_battle_royale_record_offer(
                  &result, BENCHMARK_BATTLE_ROYALE_DROPPED, 0) == 0,
          "Battle Royale records offered admitted and dropped events");
    check(benchmark_battle_royale_record_observation(
              &result, BENCHMARK_BATTLE_ROYALE_APPLIED, 10) == 0 &&
              benchmark_battle_royale_record_observation(
                  &result, BENCHMARK_BATTLE_ROYALE_FAILED, 20) == 0 &&
              benchmark_battle_royale_record_observation(
                  &result, BENCHMARK_BATTLE_ROYALE_DUPLICATE, 0) == 0,
          "application failure and duplication remain separate observations");
    check(result.outcomes.attempted == 3 && result.outcomes.admitted == 2 &&
              result.outcomes.completed == 1 && result.outcomes.failed == 1 &&
              result.outcomes.dropped == 1 && result.outcomes.pending == 0 &&
              result.delivered == 2 && result.duplicated == 1 &&
              result.resources.ipc_queue_high_water_mark == 4,
          "every Battle Royale event outcome remains visible");
    check(benchmark_battle_royale_result_validate(&result) == 0,
          "Battle Royale outcomes reconcile");
}

static void test_target_impact(void)
{
    benchmark_histogram_bin_t bins[2][4];
    benchmark_battle_royale_result_t result;
    benchmark_battle_royale_profile_t configured = profile();

    benchmark_battle_royale_result_init(&result, &configured, &bins[0][0], 4);
    check(benchmark_battle_royale_record_target_tick(&result, 50) == 0 &&
              benchmark_battle_royale_record_target_tick(&result, 80) == 0 &&
              benchmark_battle_royale_record_ordinary_command(&result, 30) ==
                  0 &&
              benchmark_battle_royale_record_ordinary_command(&result, 40) == 0,
          "target ticks and ordinary commands are sampled during garbage load");
    check(result.target_ticks == 2 &&
              result.longest_target_tick_silence_ns == 80 &&
              result.ordinary_command_latency.count == 2,
          "target progress and ordinary-command impact are retained");
}

static void test_report(void)
{
    benchmark_histogram_bin_t bins[2][4];
    benchmark_battle_royale_result_t result;
    benchmark_battle_royale_profile_t configured = profile();
    FILE *stream = tmpfile();
    FILE *parser;
    char output[8192];
    size_t length;

    benchmark_battle_royale_result_init(&result, &configured, &bins[0][0], 4);
    benchmark_battle_royale_record_offer(&result,
                                         BENCHMARK_BATTLE_ROYALE_ADMITTED, 3);
    benchmark_battle_royale_record_observation(
        &result, BENCHMARK_BATTLE_ROYALE_APPLIED, 100);
    benchmark_battle_royale_record_target_tick(&result, 50);
    benchmark_battle_royale_record_ordinary_command(&result, 25);
    result.drain_duration_ns = 20;
    result.resources.resident_memory_bytes = 4096;
    check(stream != NULL, "temporary Battle Royale report opens");
    if (stream == NULL)
        return;
    check(benchmark_battle_royale_write_json(stream, &result, 1000) == 0,
          "Battle Royale report writes");
    rewind(stream);
    length = fread(output, 1, sizeof output - 1, stream);
    output[length] = '\0';
    fclose(stream);
    check(strstr(output, "upper-bound proxy") != NULL &&
              strstr(output, "\"duplicated\":0") != NULL &&
              strstr(output, "\"ordinary_command\":{") != NULL &&
              strstr(output, "\"drain_duration_ns\":20") != NULL,
          "report labels the pairing limitation and normal-tick impact");
    parser = popen("python3 -c 'import json,sys; json.load(sys.stdin)'", "w");
    check(parser != NULL, "independent JSON parser starts");
    if (parser != NULL)
    {
        check(benchmark_battle_royale_write_json(parser, &result, 1000) == 0,
              "Battle Royale report streams to independent parser");
        check(pclose(parser) == 0, "Battle Royale report is valid JSON");
    }
}

static void test_profile_validation(void)
{
    benchmark_battle_royale_profile_t configured = profile();
    benchmark_histogram_bin_t bins[2][2];
    benchmark_battle_royale_result_t result;

    benchmark_battle_royale_result_init(&result, &configured, &bins[0][0], 2);
    check(benchmark_battle_royale_record_offer(
              &result, (benchmark_battle_royale_admission_t)-1, 0) == -1,
          "negative admission outcomes are rejected");
    check(benchmark_battle_royale_record_observation(
              &result, (benchmark_battle_royale_observation_t)-1, 0) == -1,
          "negative observation outcomes are rejected");

    configured.active_rooms = 3;
    check(benchmark_battle_royale_profile_validate(&configured) == -1,
          "unsupported room count is rejected");
    configured = profile();
    configured.active_rooms = 64;
    configured.concurrent_attackers = 64;
    check(benchmark_battle_royale_profile_validate(&configured) == 0,
          "supported maximum rooms participates in the sweep");
}

int main(void)
{
    test_output_begin("Battle Royale benchmark");
    test_event_reconciliation();
    test_target_impact();
    test_report();
    test_profile_validation();
    test_output_summary(total, failed, 0);
    return failed == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
