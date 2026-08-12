#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "libhtttp/htttp.h"
#include "test_output.h"

static uint32_t next_random(uint32_t *state)
{
    *state = *state * 1664525u + 1013904223u;
    return *state;
}

/* Serializers may generate Content-Length and Date, and may choose a header
 * order. The property is therefore semantic, never a byte-for-byte compare. */
static int same_request(const htttp_request_t *want, const htttp_request_t *got)
{
    if (strcmp(want->method, got->method) != 0 ||
        strcmp(want->path, got->path) != 0 ||
        want->body_len != got->body_len ||
        (want->body_len > 0 && memcmp(want->body, got->body,
                                      want->body_len) != 0) ||
        got->n_headers != want->n_headers + (want->body_len > 0 ? 1 : 0))
        return 0;

    for (size_t i = 0; i < want->n_headers; i++)
    {
        const char *value = htttp_header_get(got->headers, got->n_headers,
                                              want->headers[i].key);
        if (value == NULL || strcmp(value, want->headers[i].value) != 0)
            return 0;
    }
    return 1;
}

static int same_response(const htttp_response_t *want,
                         const htttp_response_t *got)
{
    if (want->status != got->status || want->body_len != got->body_len ||
        (want->body_len > 0 && memcmp(want->body, got->body,
                                      want->body_len) != 0) ||
        got->n_headers != want->n_headers + 1 +
                              (want->body_len > 0 ? 1 : 0))
        return 0;

    for (size_t i = 0; i < want->n_headers; i++)
    {
        const char *value = htttp_header_get(got->headers, got->n_headers,
                                              want->headers[i].key);
        if (value == NULL || strcmp(value, want->headers[i].value) != 0)
            return 0;
    }
    return htttp_header_get(got->headers, got->n_headers, "Date") != NULL;
}

static int check_generated_messages(uint32_t *state)
{
    static const int statuses[] = {200, 201, 400, 401, 404, 409, 413, 429,
                                   500};

    for (int iteration = 0; iteration < 2000; iteration++)
    {
        uint8_t body[96], wire[2048];
        htttp_request_t request, reparsed_request;
        htttp_response_t response, reparsed_response;
        uint32_t wire_len;

        for (size_t i = 0; i < sizeof body; i++)
            body[i] = (uint8_t)next_random(state);

        memset(&request, 0, sizeof request);
        snprintf(request.method, sizeof request.method, "M%u",
                 next_random(state));
        snprintf(request.path, sizeof request.path, "/fuzz/%u",
                 next_random(state));
        request.body = body;
        request.body_len = next_random(state) % sizeof body;
        for (unsigned int h = 0; h < next_random(state) % 4; h++)
        {
            char key[HTTTP_MAX_KEY], value[HTTTP_MAX_VALUE];
            snprintf(key, sizeof key, "X-Fuzz-%u", h);
            snprintf(value, sizeof value, "%08x", next_random(state));
            if (htttp_header_set(request.headers, &request.n_headers, key,
                                 value) != HTTTP_OK)
                return -1;
        }
        wire_len = sizeof wire;
        if (htttp_serialize_request(&request, wire, &wire_len) != HTTTP_OK ||
            htttp_parse_request(wire, wire_len, &reparsed_request) != HTTTP_OK ||
            !same_request(&request, &reparsed_request))
            return -1;

        memset(&response, 0, sizeof response);
        response.status = statuses[next_random(state) %
                                   (sizeof statuses / sizeof statuses[0])];
        response.body = body;
        response.body_len = next_random(state) % sizeof body;
        if (htttp_header_set(response.headers, &response.n_headers, "X-Fuzz",
                             "semantic") != HTTTP_OK)
            return -1;
        wire_len = sizeof wire;
        if (htttp_serialize_response(&response, wire, &wire_len) != HTTTP_OK ||
            htttp_parse_response(wire, wire_len, &reparsed_response) !=
                HTTTP_OK ||
            !same_response(&response, &reparsed_response))
            return -1;
    }
    return 0;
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
    if (check_generated_messages(&state) != 0)
    {
        test_output_failure_detail("valid parse-serialize-parse mismatch",
                                   __FILE__, __LINE__);
        test_output_fail("2000 generated semantic round trips");
        test_output_summary(2, 1, 0);
        return 1;
    }
    test_output_pass("2000 generated semantic round trips");
    test_output_summary(2, 0, 0);
    return 0;
}
