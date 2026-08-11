/* Deterministic, bounded smoke fuzzing of public security and configuration
 * entry points. This deliberately has no libFuzzer dependency, so it also
 * runs in ordinary CI and sanitizer builds. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "libtetrisauth/jwt.h"
#include "libtetrissh/tetrissh.h"
#include "libtetrisutil/rc.h"
#include "test_output.h"

#define FUZZ_DEADLINE_S 15

static uint32_t next_random(uint32_t *state)
{
    *state = *state * 1664525u + 1013904223u;
    return *state;
}

static int jwt_result_is_known(jwt_result_t result)
{
    return result == JWT_OK || result == JWT_E_MALFORMED ||
           result == JWT_E_SIGNATURE || result == JWT_E_ALG ||
           result == JWT_E_CLAIMS || result == JWT_E_EXPIRED;
}

/* jwt_verify() takes a NUL-terminated token. Generated inputs are therefore
 * bounded to its documented maximum before the terminating byte is supplied. */
static int fuzz_jwt(uint32_t *state)
{
    static const unsigned char secret[JWT_SECRET_MIN_LEN] = {
        0x5a, 0x61, 0x19, 0xf4, 0x88, 0xb2, 0x0d, 0x36,
        0xe7, 0x41, 0x9c, 0x57, 0x2a, 0xdd, 0x03, 0x6e,
        0x94, 0x18, 0xc3, 0x70, 0x4f, 0xa5, 0x2e, 0xb9,
        0x67, 0x0c, 0xd8, 0x31, 0xfe, 0x46, 0x8a, 0x15,
    };

    for (int iteration = 0; iteration < 10000; iteration++)
    {
        char token[JWT_MAX_LEN];
        jwt_claims_t claims;
        size_t length = next_random(state) % JWT_MAX_LEN;
        for (size_t i = 0; i < length; i++)
            token[i] = (char)next_random(state);
        token[length] = '\0';

        if (!jwt_result_is_known(jwt_verify(token, secret, sizeof secret,
                                            1700000000, &claims)))
            return -1;
    }
    return 0;
}

/* Each frame writer is closed before recv starts. A malformed advertised size
 * therefore resolves as a framing error or EOF, never waits for more fuzzer
 * bytes. The separate session integration suite owns cryptographic vectors. */
static int fuzz_secure_frame_headers(uint32_t *state)
{
    for (int iteration = 0; iteration < 2000; iteration++)
    {
        int sv[2];
        session_t session;
        uint8_t out[16];
        uint32_t out_len = sizeof out;
        uint32_t declared = next_random(state);
        uint8_t header[4] = {
            (uint8_t)(declared >> 24), (uint8_t)(declared >> 16),
            (uint8_t)(declared >> 8), (uint8_t)declared,
        };

        if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0)
            return -1;
        memset(&session, 0, sizeof session);
        session.established = 1;
        session.fd = sv[0];
        if (write(sv[1], header, sizeof header) != (ssize_t)sizeof header)
        {
            close(sv[0]);
            close(sv[1]);
            return -1;
        }
        close(sv[1]);

        int result = session_recv(&session, out, &out_len);
        close(sv[0]);
        if (result != SESSION_ERR_IO && result != SESSION_ERR_TOOBIG)
            return -1;
    }
    return 0;
}

/* rc_get is intentionally file-backed. One short-lived scratch root preserves
 * that public boundary while producing deterministic malformed configuration
 * files, including invalid whitespace, duplicate directives, and bare bytes. */
static int fuzz_configuration(uint32_t *state)
{
    char dir[] = "/tmp/tetrish-config-fuzz-XXXXXX";
    char path[sizeof dir + sizeof "/.tetrishrc"];

    if (mkdtemp(dir) == NULL)
        return -1;
    snprintf(path, sizeof path, "%s/.tetrishrc", dir);
    if (setenv("TETRISH_ROOT", dir, 1) != 0)
    {
        rmdir(dir);
        return -1;
    }

    for (int iteration = 0; iteration < 1000; iteration++)
    {
        char input[512], out[64];
        size_t length = next_random(state) % sizeof input;
        FILE *file = fopen(path, "wb");
        if (file == NULL)
            goto fail;
        for (size_t i = 0; i < length; i++)
        {
            uint32_t r = next_random(state);
            input[i] = (r % 17 == 0) ? '\n' : (char)(' ' + r % 95);
        }
        if (fwrite(input, 1, length, file) != length || fclose(file) != 0)
            goto fail;

        rc_reload();
        rc_get_status_t result = rc_get("fuzz_key", "fallback", out,
                                        sizeof out);
        if (result != RC_VALUE_FOUND && result != RC_VALUE_ABSENT &&
            result != RC_VALUE_INVALID && result != RC_NO_FILE)
            goto fail;
    }

    rc_reload();
    unsetenv("TETRISH_ROOT");
    unlink(path);
    rmdir(dir);
    return 0;

fail:
    rc_reload();
    unsetenv("TETRISH_ROOT");
    unlink(path);
    rmdir(dir);
    return -1;
}

static int run(const char *name, int (*fn)(uint32_t *), uint32_t *state)
{
    if (fn(state) != 0)
    {
        test_output_fail(name);
        return -1;
    }
    test_output_pass(name);
    return 0;
}

int main(void)
{
    uint32_t state = 0x97c0ffeeu;
    int failures = 0;

    alarm(FUZZ_DEADLINE_S);
    test_output_begin("test_auth_protocol_fuzz_smoke");
    failures += run("10000 bounded JWT inputs", fuzz_jwt, &state) != 0;
    failures += run("2000 bounded secure-frame headers",
                    fuzz_secure_frame_headers, &state) != 0;
    failures += run("1000 bounded configuration files", fuzz_configuration,
                    &state) != 0;
    alarm(0);
    test_output_summary(3, failures, 0);
    return failures == 0 ? 0 : 1;
}
