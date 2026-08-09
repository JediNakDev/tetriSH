/* Socketpair tests for libtetrissh: handshake, traffic, failure paths.
 * Each test forks: child = server (session_accept), parent = client.
 * Run from repo root (auth/ paths are relative): make test */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <openssl/pem.h>
#include <openssl/evp.h>
#include "libtetrissh/tetrissh.h"

#define CA_PATH "auth/cacsertificate.crt"
#define KEY_PATH "auth/private_key.pem"
#define CERT_PATH "auth/server_signed.crt"

static int tests_run = 0, tests_failed = 0;

#define CHECK(cond, msg)                                                       \
    do                                                                         \
    {                                                                          \
        if (!(cond))                                                           \
        {                                                                      \
            fprintf(stderr, "    FAIL: %s (%s:%d)\n", msg, __FILE__,           \
                    __LINE__);                                                 \
            return -1;                                                         \
        }                                                                      \
    } while (0)

static EVP_PKEY *load_priv(void)
{
    FILE *fp = fopen(KEY_PATH, "rb");
    if (!fp)
        return NULL;
    EVP_PKEY *k = PEM_read_PrivateKey(fp, NULL, NULL, NULL);
    fclose(fp);
    return k;
}

/* Child exit codes: 0 = expected behaviour, anything else = which step broke.
 */

/* Handshake + echo both directions. */
static int test_roundtrip(void)
{
    int sv[2];
    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0, "socketpair");
    pid_t pid = fork();
    CHECK(pid >= 0, "fork");
    if (pid == 0)
    { /* server */
        close(sv[0]);
        alarm(10);
        EVP_PKEY *priv = load_priv();
        if (!priv)
            _exit(10);
        session_t srv;
        if (session_accept(&srv, sv[1], priv, CERT_PATH) != SESSION_OK)
            _exit(11);
        uint8_t buf[64];
        uint32_t len = sizeof(buf);
        if (session_recv(&srv, buf, &len) != SESSION_OK)
            _exit(12);
        if (session_send(&srv, buf, len) != SESSION_OK)
            _exit(13); /* echo */
        session_close(&srv);
        EVP_PKEY_free(priv);
        _exit(0);
    }
    close(sv[1]);
    alarm(10);
    session_t cli;
    CHECK(session_connect(&cli, sv[0], CA_PATH) == SESSION_OK,
          "session_connect");
    const char *msg = "hello, tetriSH";
    CHECK(session_send(&cli, (const uint8_t *)msg, (uint32_t)strlen(msg)) ==
              SESSION_OK,
          "send");
    uint8_t buf[64];
    uint32_t len = sizeof(buf);
    CHECK(session_recv(&cli, buf, &len) == SESSION_OK, "recv echo");
    CHECK(len == strlen(msg) && memcmp(buf, msg, len) == 0, "echo payload");
    session_close(&cli);
    close(sv[0]);
    alarm(0);
    int st;
    waitpid(pid, &st, 0);
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0, "server exit status");
    return 0;
}

/* Oversized sends rejected before any I/O (fd = -1 would error otherwise).
 * Plaintext of exactly SESSION_MAX_FRAME also rejected: the limit is on the
 * wire frame, and ciphertext overhead pushes it past 64 KiB (A2). */
static int test_send_toobig_no_io(void)
{
    session_t s;
    memset(&s, 0, sizeof(s));
    s.established = 1;
    s.fd = -1;
    uint8_t *big = malloc(SESSION_MAX_FRAME + 1);
    CHECK(big != NULL, "malloc");
    memset(big, 'x', SESSION_MAX_FRAME + 1);
    CHECK(session_send(&s, big, SESSION_MAX_FRAME + 1) == SESSION_ERR_TOOBIG,
          "over-limit plaintext");
    CHECK(session_send(&s, big, SESSION_MAX_FRAME) == SESSION_ERR_TOOBIG,
          "wire frame over limit");
    free(big);
    return 0;
}

/* Peer dies mid-handshake: server must return SESSION_ERR_IO, not crash (S1).
 */
static int test_peer_death_mid_handshake(void)
{
    int sv[2];
    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0, "socketpair");
    pid_t pid = fork();
    CHECK(pid >= 0, "fork");
    if (pid == 0)
    { /* server */
        close(sv[0]);
        alarm(10);
        EVP_PKEY *priv = load_priv();
        if (!priv)
            _exit(10);
        session_t srv;
        int rc = session_accept(&srv, sv[1], priv, CERT_PATH);
        _exit(rc == SESSION_ERR_IO ? 0 : 20);
    }
    close(sv[1]);
    /* valid nonce_len (32), then vanish before sending the nonce */
    unsigned char hdr[8] = {0, 0, 0, 0, 0, 0, 0, 32};
    CHECK(write(sv[0], hdr, sizeof(hdr)) == (ssize_t)sizeof(hdr),
          "write header");
    close(sv[0]);
    int st;
    waitpid(pid, &st, 0);
    CHECK(!WIFSIGNALED(st),
          "server not killed by signal (segfault regression)");
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0,
          "server returned SESSION_ERR_IO");
    return 0;
}

/* Hostile nonce_len (1 GiB) must be rejected as PROTO before malloc (S2). */
static int test_malicious_nonce_len(void)
{
    int sv[2];
    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0, "socketpair");
    pid_t pid = fork();
    CHECK(pid >= 0, "fork");
    if (pid == 0)
    { /* server */
        close(sv[0]);
        alarm(10);
        EVP_PKEY *priv = load_priv();
        if (!priv)
            _exit(10);
        session_t srv;
        int rc = session_accept(&srv, sv[1], priv, CERT_PATH);
        _exit(rc == SESSION_ERR_PROTO ? 0 : 21);
    }
    close(sv[1]);
    unsigned char hdr[8] = {0, 0, 0, 0, 0x40, 0, 0, 0}; /* 2^30 */
    CHECK(write(sv[0], hdr, sizeof(hdr)) == (ssize_t)sizeof(hdr),
          "write header");
    close(sv[0]);
    int st;
    waitpid(pid, &st, 0);
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0,
          "server returned SESSION_ERR_PROTO");
    return 0;
}

/* Client verifying against the wrong CA must get SESSION_ERR_AUTH. */
static int test_forged_cert(void)
{
    int sv[2];
    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0, "socketpair");
    pid_t pid = fork();
    CHECK(pid >= 0, "fork");
    if (pid == 0)
    { /* server: normal, will hit IO error when client bails */
        close(sv[0]);
        alarm(10);
        EVP_PKEY *priv = load_priv();
        if (!priv)
            _exit(10);
        session_t srv;
        int rc = session_accept(&srv, sv[1], priv, CERT_PATH);
        _exit(rc == SESSION_ERR_IO ? 0 : 22);
    }
    close(sv[1]);
    alarm(10);
    session_t cli;
    /* server's own cert is not the CA that signed it */
    int rc = session_connect(&cli, sv[0], CERT_PATH);
    close(sv[0]);
    alarm(0);
    CHECK(rc == SESSION_ERR_AUTH, "connect rejects wrong CA");
    CHECK(cli.established == 0, "session not established");
    int st;
    waitpid(pid, &st, 0);
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0, "server saw clean IO abort");
    return 0;
}

/* Oversized advertised frame length: TOOBIG, session marked dead (A3),
 * further recv refused as PROTO. */
static int test_oversized_frame(void)
{
    int sv[2];
    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0, "socketpair");
    pid_t pid = fork();
    CHECK(pid >= 0, "fork");
    if (pid == 0)
    { /* server */
        close(sv[0]);
        alarm(10);
        EVP_PKEY *priv = load_priv();
        if (!priv)
            _exit(10);
        session_t srv;
        if (session_accept(&srv, sv[1], priv, CERT_PATH) != SESSION_OK)
            _exit(11);
        uint8_t buf[64];
        uint32_t len = sizeof(buf);
        if (session_recv(&srv, buf, &len) != SESSION_ERR_TOOBIG)
            _exit(30);
        /* The RECEIVE side dies, not the whole session: we never consumed the
         * oversize body, so what we are fed is out of sync while what we write
         * is fine. That asymmetry is what lets the app answer 413. */
        if (srv.recv_dead == 0)
            _exit(31);
        if (srv.established == 0)
            _exit(33);
        /* The one send the app still owes the peer. */
        if (session_send(&srv, (const uint8_t *)"413", 3) != SESSION_OK)
            _exit(34);
        len = sizeof(buf);
        if (session_recv(&srv, buf, &len) != SESSION_ERR_PROTO)
            _exit(32);
        _exit(0);
    }
    close(sv[1]);
    alarm(10);
    session_t cli;
    CHECK(session_connect(&cli, sv[0], CA_PATH) == SESSION_OK,
          "session_connect");
    unsigned char hdr[4] = {0x00, 0x10, 0x00, 0x00}; /* 1 MiB advertised */
    CHECK(write(sv[0], hdr, sizeof(hdr)) == (ssize_t)sizeof(hdr),
          "write raw frame header");
    /* Read the server's parting frame before closing, so its send has a peer
     * to write to - that send is the point of the test. */
    uint8_t parting[128];
    uint32_t plen = sizeof(parting);
    CHECK(session_recv(&cli, parting, &plen) == SESSION_OK,
          "parting frame arrives");
    close(sv[0]);
    alarm(0);
    int st;
    waitpid(pid, &st, 0);
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0, "server TOOBIG then PROTO");
    return 0;
}

/* Undersized recv buffer: NOSPACE, frame discarded, session stays usable. */
static int test_nospace_recoverable(void)
{
    int sv[2];
    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0, "socketpair");
    pid_t pid = fork();
    CHECK(pid >= 0, "fork");
    if (pid == 0)
    { /* server */
        close(sv[0]);
        alarm(10);
        EVP_PKEY *priv = load_priv();
        if (!priv)
            _exit(10);
        session_t srv;
        if (session_accept(&srv, sv[1], priv, CERT_PATH) != SESSION_OK)
            _exit(11);
        uint8_t small[8];
        uint32_t len = sizeof(small);
        if (session_recv(&srv, small, &len) != SESSION_ERR_NOSPACE)
            _exit(40);
        uint8_t buf[64];
        len = sizeof(buf);
        if (session_recv(&srv, buf, &len) != SESSION_OK)
            _exit(41);
        if (len != 6 || memcmp(buf, "second", 6) != 0)
            _exit(42);
        if (session_send(&srv, (const uint8_t *)"ok", 2) != SESSION_OK)
            _exit(43);
        _exit(0);
    }
    close(sv[1]);
    alarm(10);
    session_t cli;
    CHECK(session_connect(&cli, sv[0], CA_PATH) == SESSION_OK,
          "session_connect");
    const char *big = "0123456789abcdef"; /* 16 > server's 8-byte buffer */
    CHECK(session_send(&cli, (const uint8_t *)big, 16) == SESSION_OK,
          "send big");
    CHECK(session_send(&cli, (const uint8_t *)"second", 6) == SESSION_OK,
          "send second");
    uint8_t buf[16];
    uint32_t len = sizeof(buf);
    CHECK(session_recv(&cli, buf, &len) == SESSION_OK, "recv ok-ack");
    CHECK(len == 2 && memcmp(buf, "ok", 2) == 0, "ack payload");
    close(sv[0]);
    alarm(0);
    int st;
    waitpid(pid, &st, 0);
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0,
          "server NOSPACE then recovered");
    return 0;
}

#define RUN(fn)                                                                \
    do                                                                         \
    {                                                                          \
        tests_run++;                                                           \
        printf("%-34s ", #fn);                                                 \
        fflush(stdout);                                                        \
        if (fn() == 0)                                                         \
            printf("PASS\n");                                                  \
        else                                                                   \
        {                                                                      \
            printf("FAIL\n");                                                  \
            tests_failed++;                                                    \
        }                                                                      \
    } while (0)

int main(void)
{
    if (access(KEY_PATH, R_OK) != 0 || access(CERT_PATH, R_OK) != 0 ||
        access(CA_PATH, R_OK) != 0)
    {
        fprintf(stderr,
                "missing key material: need %s, %s, %s (run from repo root)\n",
                KEY_PATH, CERT_PATH, CA_PATH);
        return 2;
    }
    signal(SIGPIPE, SIG_IGN); /* broken-pipe paths must return -1, not die */

    RUN(test_roundtrip);
    RUN(test_send_toobig_no_io);
    RUN(test_peer_death_mid_handshake);
    RUN(test_malicious_nonce_len);
    RUN(test_forged_cert);
    RUN(test_oversized_frame);
    RUN(test_nospace_recoverable);

    printf("\n%d/%d passed\n", tests_run - tests_failed, tests_run);
    return tests_failed ? 1 : 0;
}
