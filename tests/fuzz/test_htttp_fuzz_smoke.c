#include <stdint.h>
#include <stdio.h>

#include "libhtttp/htttp.h"
#include "test_output.h"

static uint32_t next_random(uint32_t *state)
{
    *state = *state * 1664525u + 1013904223u;
    return *state;
}

int main(void)
{
    uint8_t input[2048];
    uint32_t state = 0x84u;
    test_output_begin("test_htttp_fuzz_smoke");
    for (int iteration = 0; iteration < 10000; iteration++)
    {
        uint32_t length = next_random(&state) % sizeof input;
        for (uint32_t i = 0; i < length; i++)
            input[i] = (uint8_t)next_random(&state);
        htttp_request_t request;
        htttp_response_t response;
        (void)htttp_parse_request(input, length, &request);
        (void)htttp_parse_response(input, length, &response);
    }
    test_output_pass("10000 deterministic malformed frames");
    test_output_summary(1, 0, 0);
    return 0;
}
