/* Tests for libtetrisauth's entry point.
 *
 * Phase 4 (#54). One file, three sections, split at #55's line rather than at
 * "unit vs integration", following tests/test_db.c's macro and driver shape:
 *
 *   A. No socket, no server   tauth_offer() and the pure logic behind it,
 *                             plus #58's jwt_secret fixtures (this is the
 *                             only section that exists so far - tauth_login()
 *                             and tauth_offer() are still #55's stub).
 *   B. Socketpair, scripted peer   tauth_login()'s control flow
 *   C. Live SocketRunner   the queries themselves, skipped without a JVM
 *
 * Three things about this suite that are decisions, not omissions:
 *
 *   - ALMOST EVERY CASE IN A AND B FORKS. #55's file-statics never reset and
 *     the rc_load() happens on first call, so a case that wants a different
 *     auth_max_attempts or a fresh counter gets one by being a child process.
 *     That is the design being tested honestly: one process, one client. There
 *     is deliberately no tauth_reset_for_test().
 *   - NO CASE ASSERTS ON ELAPSED WALL-CLOCK TIME, including the two that exist
 *     to pin deadlines. Both assert a 500 under an alarm() watchdog, which
 *     distinguishes "returned with the right answer" from "hung" with no
 *     tolerance to tune.
 *   - TETRISH_REQUIRE_RUNNER=1 turns a skip into a failure, and CI sets it.
 *     The skip line names `java` and the jar separately, because they are
 *     different problems with different fixes and one message for both is why
 *     nobody noticed the database tests had never run on a push.
 *
 * The two load-bearing cases, so they are not written as ordinary coverage:
 * the four-process registration sweep over pre-fill counts 0..15 (a sweep,
 * because four children against an empty table pass on a build with the
 * semaphore deleted), and GUEST succeeding with the database provably absent.
 *
 * Full checklist: #54, plus #58's five secret-file cases.
 *
 * === #58's secret-file cases (Section A) ===
 *
 * All fixtures under one temp TETRISH_ROOT, no JVM, no fork - varying a file
 * on disk rather than an rc value holds no static and needs none of the
 * process-isolation the rest of this suite pays for. #56 means a 500 never
 * moves the attempt counter, so these are pure return-value checks against
 * tauth_secret_load()/tauth_secret_provision() directly.
 *
 * Run from the repo root: make test */
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "libtetrisauth/provision.h"

#define TEST_ROOT "var/auth_test"
#define TEST_SECRET_PATH TEST_ROOT "/auth/jwt_secret"

/* Kills the process if a case that must not block does. Asserts "it returned",
 * not "it returned within N ms", so there is no threshold to tune. */
#define WATCHDOG_SECS 20

static int tests_run = 0, tests_failed = 0;

#define CHECK(cond, msg)                                                  \
  do {                                                                    \
    if (!(cond)) {                                                        \
      fprintf(stderr, "    FAIL: %s (%s:%d)\n", msg, __FILE__, __LINE__); \
      return -1;                                                          \
    }                                                                     \
  } while (0)

static void run(const char *name, int (*fn)(void)) {
  printf("  %s\n", name);
  tests_run++;
  if (fn() != 0)
    tests_failed++;
}

static void reset_root(void) {
  (void)unlink(TEST_SECRET_PATH);
  (void)rmdir(TEST_ROOT "/auth");
  (void)rmdir(TEST_ROOT);
}

static void make_dir(void) {
  (void)mkdir(TEST_ROOT, 0700);
  (void)mkdir(TEST_ROOT "/auth", 0700);
}

/*
 * Write len arbitrary bytes to TEST_SECRET_PATH at the given mode. Returns 0
 * or -1, and the caller must CHECK it: a silently failed fixture leaves the
 * file ABSENT, and four of the cases below expect -1 from an absent file too,
 * so an unchecked failure here passes them for entirely the wrong reason.
 */
static int write_secret(size_t len, mode_t mode) {
  unsigned char buf[64];
  int fd = open(TEST_SECRET_PATH, O_CREAT | O_WRONLY | O_TRUNC, mode);
  if (fd < 0)
    return -1;

  memset(buf, 'k', sizeof buf);
  if (len > 0 && write(fd, buf, len) != (ssize_t)len) {
    close(fd);
    return -1;
  }
  close(fd);

  /* O_CREAT's mode is masked by umask, so set it explicitly. */
  return chmod(TEST_SECRET_PATH, mode);
}

/* --- the five no-socket cases --- */

static int test_absent_is_500(void) {
  reset_root();
  make_dir();

  unsigned char out[64];
  int rc = tauth_secret_load(TEST_ROOT, out, sizeof out);
  CHECK(rc == -1, "absent secret must be refused, not created");

  reset_root();
  return 0;
}

static int test_loose_mode_is_500(void) {
  reset_root();
  make_dir();
  CHECK(write_secret(32, 0644) == 0, "fixture: write a 0644 secret");

  unsigned char out[64];
  int rc = tauth_secret_load(TEST_ROOT, out, sizeof out);
  CHECK(rc == -1, "group/other-readable secret must be refused");

  reset_root();
  return 0;
}

static int test_short_secret_is_500(void) {
  reset_root();
  make_dir();
  CHECK(write_secret(31, 0600) == 0, "fixture: write a 31-byte secret");

  unsigned char out[64];
  int rc = tauth_secret_load(TEST_ROOT, out, sizeof out);
  CHECK(rc == -1, "a 31-byte secret is below RFC 7518's floor and must be refused");

  reset_root();
  return 0;
}

static int test_oversized_secret_is_500(void) {
  reset_root();
  make_dir();
  CHECK(write_secret(65, 0600) == 0, "fixture: write a 65-byte secret");

  unsigned char out[128];
  int rc = tauth_secret_load(TEST_ROOT, out, sizeof out);
  CHECK(rc == -1, "a 65-byte secret is above the HMAC block size and must be refused");

  reset_root();
  return 0;
}

/*
 * A FIFO is the case S_ISREG exists for, and it is the one that cannot be
 * caught by asserting on a return value alone: a bare open(O_RDONLY) on a
 * FIFO BLOCKS UNTIL A WRITER APPEARS, so the check never runs and the session
 * hangs holding a client that has already handshaked. This case was written
 * against exactly that bug and reproduced it.
 *
 * The watchdog is the assertion. It distinguishes "refused" from "never
 * returned" with no elapsed time to measure and no threshold to tune, which
 * is this suite's rule for every case that could hang.
 */
static int test_fifo_is_refused_not_read(void) {
  reset_root();
  make_dir();
  CHECK(mkfifo(TEST_SECRET_PATH, 0600) == 0, "fixture: mkfifo");

  unsigned char out[64];
  alarm(WATCHDOG_SECS);
  int rc = tauth_secret_load(TEST_ROOT, out, sizeof out);
  alarm(0);
  CHECK(rc == -1, "a FIFO must be refused on S_ISREG, not opened and read");

  reset_root();
  return 0;
}

static int test_valid_secret_loads(void) {
  reset_root();
  make_dir();
  CHECK(write_secret(32, 0600) == 0, "fixture: write a 32-byte secret");

  unsigned char out[64];
  int rc = tauth_secret_load(TEST_ROOT, out, sizeof out);
  CHECK(rc == 32, "a 32-byte, 0600 secret must load and return its length");

  reset_root();
  return 0;
}

/* The chmod recovery: 0644 refuses, chmod 0600 in place, the very next
 * attempt in the same process succeeds - no restart, nothing cached. */
static int test_chmod_recovers_without_restart(void) {
  reset_root();
  make_dir();
  CHECK(write_secret(32, 0644) == 0, "fixture: write a 0644 secret");

  unsigned char out[64];
  int rc = tauth_secret_load(TEST_ROOT, out, sizeof out);
  CHECK(rc == -1, "first attempt against a loose file must be refused");

  CHECK(chmod(TEST_SECRET_PATH, 0600) == 0, "chmod 0600 must succeed");

  rc = tauth_secret_load(TEST_ROOT, out, sizeof out);
  CHECK(rc == 32, "the same process, same file, must recover with no restart");

  reset_root();
  return 0;
}

/* --- provisioning --- */

static int test_provision_creates_usable_secret(void) {
  reset_root();
  make_dir();

  char err[128];
  int rc = tauth_secret_provision(TEST_ROOT, err, sizeof err);
  CHECK(rc == 0, "provisioning an absent secret must succeed");

  struct stat st;
  CHECK(stat(TEST_SECRET_PATH, &st) == 0, "the secret file must exist after provisioning");
  CHECK((st.st_mode & 0777) == 0600, "a freshly created secret must be mode 0600");
  CHECK(st.st_size == 32, "a freshly created secret must be exactly 32 bytes");

  unsigned char out[64];
  CHECK(tauth_secret_load(TEST_ROOT, out, sizeof out) == 32,
        "a freshly provisioned secret must load cleanly");

  reset_root();
  return 0;
}

/* Provisioning twice must not rotate the key underneath anyone holding it. */
static int test_provision_is_idempotent(void) {
  reset_root();
  make_dir();

  char err[128];
  CHECK(tauth_secret_provision(TEST_ROOT, err, sizeof err) == 0,
        "first provision must succeed");

  unsigned char first[64];
  CHECK(tauth_secret_load(TEST_ROOT, first, sizeof first) == 32, "first load must succeed");

  CHECK(tauth_secret_provision(TEST_ROOT, err, sizeof err) == 0,
        "second provision against an existing usable key must succeed");

  unsigned char second[64];
  CHECK(tauth_secret_load(TEST_ROOT, second, sizeof second) == 32, "second load must succeed");
  CHECK(memcmp(first, second, 32) == 0,
        "provisioning twice must not rotate an existing key");

  reset_root();
  return 0;
}

/* Provisioning never repairs - it validates or refuses, and it never calls
 * chmod on a file it did not create. */
static int test_provision_never_repairs(void) {
  reset_root();
  make_dir();
  CHECK(write_secret(32, 0644) == 0, "fixture: write a 0644 secret");

  char err[128];
  int rc = tauth_secret_provision(TEST_ROOT, err, sizeof err);
  CHECK(rc == -1, "provisioning over a loose existing secret must refuse, not repair");

  struct stat st;
  CHECK(stat(TEST_SECRET_PATH, &st) == 0, "the file must still be there");
  CHECK((st.st_mode & 0777) == 0644, "provision must not have touched the mode");

  reset_root();
  return 0;
}

int main(void) {
  printf("test_auth\n");

  run("no socket: absent secret -> 500", test_absent_is_500);
  run("no socket: 0644 secret -> 500", test_loose_mode_is_500);
  run("no socket: 31-byte secret -> 500", test_short_secret_is_500);
  run("no socket: 65-byte secret -> 500", test_oversized_secret_is_500);
  run("no socket: a FIFO is refused on S_ISREG, not read", test_fifo_is_refused_not_read);
  run("no socket: 32-byte 0600 secret loads", test_valid_secret_loads);
  run("no socket: chmod 0600 recovers in the same process, no restart",
      test_chmod_recovers_without_restart);
  run("provision: creates a usable 32-byte 0600 secret", test_provision_creates_usable_secret);
  run("provision: twice in a row does not rotate the key", test_provision_is_idempotent);
  run("provision: never repairs a loose existing secret", test_provision_never_repairs);

  printf("  (STUB: tauth_login()/tauth_offer() coverage - #55 is not built yet)\n");

  printf("%d test(s), %d failed\n", tests_run, tests_failed);
  return tests_failed == 0 ? 0 : 1;
}
