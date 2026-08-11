#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "system_metrics.h"
#include "test_output.h"

static int total;
static int failed;

static void check(int condition, const char *message)
{
    test_output_check(&total, &failed, message, condition);
}

static void test_layouts(void)
{
    check(system_benchmark_room_for_client(SYSTEM_LAYOUT_ONE_ROOM, 253) == 1,
          "one-room layout maps every reference client to room one");
    check(system_benchmark_room_for_client(SYSTEM_LAYOUT_ONE_PLAYER_PER_ROOM,
                                           253) == 254,
          "one-player layout maps the last reference client");
    check(system_benchmark_room_for_client(SYSTEM_LAYOUT_UNEVEN_TWENTY_ROOMS,
                                           0) == 1 &&
              system_benchmark_room_for_client(
                  SYSTEM_LAYOUT_UNEVEN_TWENTY_ROOMS, 8) == 1 &&
              system_benchmark_room_for_client(
                  SYSTEM_LAYOUT_UNEVEN_TWENTY_ROOMS, 9) == 2 &&
              system_benchmark_room_for_client(
                  SYSTEM_LAYOUT_UNEVEN_TWENTY_ROOMS, 253) == 20,
          "uneven distribution covers exactly 254 reference clients");
    check(system_benchmark_room_for_client(SYSTEM_LAYOUT_UNEVEN_TWENTY_ROOMS,
                                           254) == -1,
          "uneven distribution rejects clients beyond the reference workload");
}

static void test_reconciliation_and_configuration(void)
{
    system_benchmark_client_metrics_t clients[] = {
        {.offered_commands = 10,
         .successful_sends = 10,
         .state_frames = 12,
         .longest_silence_ns = 500},
        {.offered_commands = 10,
         .successful_sends = 9,
         .state_frames = 11,
         .longest_silence_ns = 700,
         .disconnects = 1},
    };
    system_benchmark_result_t result = {
        .clients = 2,
        .layout = SYSTEM_LAYOUT_ONE_ROOM,
        .command_interval_ms = SYSTEM_BENCHMARK_REFERENCE_INTERVAL_MS,
        .duration_ns = 2000,
        .per_client = clients,
        .resources = {.cpu_user_ns = 1, .shutdown_duration_ns = 2},
    };
    benchmark_outcomes_t outcomes;
    FILE *output = tmpfile();
    char text[2048] = {0};

    check(system_benchmark_reconcile(&result, &outcomes) == 0,
          "client operations reconcile into benchmark outcomes");
    check(outcomes.attempted == 20 && outcomes.admitted == 19 &&
              outcomes.completed == 18 && outcomes.disconnected == 1 &&
              outcomes.dropped == 1,
          "reconciliation preserves offered sends disconnects and drops");
    check(output != NULL &&
              system_benchmark_write_configuration(output, &result) == 0,
          "system configuration writes");
    rewind(output);
    (void)fread(text, 1, sizeof text - 1, output);
    fclose(output);
    check(strstr(text, "\"frames\":[12,11]") != NULL &&
              strstr(text, "\"longest_silence_ns\":[500,700]") != NULL,
          "configuration carries per-client STATE cadence and silence");
    check(strstr(text, "\"reference_offered_commands_per_second\":2540") !=
              NULL,
          "reference offered rate is explicit");
}

int main(void)
{
    test_output_begin("system benchmark metrics");
    test_layouts();
    test_reconciliation_and_configuration();
    test_output_summary(total, failed, 0);
    return failed == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
