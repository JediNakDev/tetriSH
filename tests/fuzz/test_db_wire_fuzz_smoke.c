/* Deterministic fuzzer for the database runner's line protocol. Every input
 * is supplied by a pipe whose write end is closed before parsing, so a missing
 * terminator is always EOF rather than a wait for a fuzzer peer. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "wire.h"
#include "test_output.h"

#define FUZZ_DEADLINE_S 15

static uint32_t next_random(uint32_t *state)
{
    *state = *state * 1664525u + 1013904223u;
    return *state;
}

static db_status_t response_for(const uint8_t *input, size_t length)
{
    int pipefd[2];
    char body[DB_BODY_MAX];
    db_wire_t wire;

    if (pipe(pipefd) != 0)
        return DB_IO;
    if (length > 0 &&
        write(pipefd[1], input, length) != (ssize_t)length)
    {
        close(pipefd[0]);
        close(pipefd[1]);
        return DB_IO;
    }
    close(pipefd[1]);
    memset(&wire, 0, sizeof wire);
    wire.fd = pipefd[0];
    db_status_t result = db_wire_response(&wire, body, sizeof body,
                                          DB_NO_DEADLINE);
    close(pipefd[0]);
    return result;
}

static int known_status(db_status_t status)
{
    return status == DB_OK || status == DB_RETRY || status == DB_ERROR ||
           status == DB_IO;
}

static int test_regression_corpus(void)
{
    static const uint8_t ok[] = "row\n<<END ok>>\n";
    static const uint8_t retry[] = "<<END retry>>\n";
    /* A marker is a complete line only with its terminating LF. Keep this
     * minimized wire seed outside a fuzzer so every profile retains it. */
    static const uint8_t truncated_marker[] = "<<END ok>>";

    if (response_for(ok, sizeof ok - 1) != DB_OK ||
        response_for(retry, sizeof retry - 1) != DB_RETRY ||
        response_for(truncated_marker, sizeof truncated_marker - 1) != DB_IO)
        return -1;
    return 0;
}

static int test_generated_wire_data(void)
{
    uint8_t input[1024];
    uint32_t state = 0x97dba11u;

    for (int iteration = 0; iteration < 10000; iteration++)
    {
        size_t length = next_random(&state) % sizeof input;
        for (size_t i = 0; i < length; i++)
            input[i] = (uint8_t)next_random(&state);
        if (!known_status(response_for(input, length)))
            return -1;
    }
    return 0;
}

int main(void)
{
    int failures = 0;

    alarm(FUZZ_DEADLINE_S);
    test_output_begin("test_db_wire_fuzz_smoke");
    if (test_regression_corpus() == 0)
        test_output_pass("line-protocol regression corpus");
    else
    {
        test_output_fail("line-protocol regression corpus");
        failures++;
    }
    if (test_generated_wire_data() == 0)
        test_output_pass("10000 deterministic wire inputs");
    else
    {
        test_output_fail("10000 deterministic wire inputs");
        failures++;
    }
    alarm(0);
    test_output_summary(2, failures, 0);
    return failures == 0 ? 0 : 1;
}
