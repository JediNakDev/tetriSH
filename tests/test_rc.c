/* Public-interface tests for the .tetrishrc configuration contract.
 *
 * Every reader now asks rc_get() for the keys it owns, by name, so a fixture
 * is a directory holding a .tetrishrc with TETRISD_ROOT pointed at it - the
 * same thing the daemons see.
 *
 * Run from the repo root: make bin/test_rc && ./bin/test_rc */
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "libcommon/rc.h"
#include "libtetrisauth/config.h"
#include "libtetrisdb/socket/runner.h"
#include "tetrislogd/tetrislogd.h"

static int tests_run;
static int tests_failed;

#define CHECK(cond, msg)                                                       \
  do {                                                                         \
    if (!(cond)) {                                                             \
      fprintf(stderr, "    FAIL: %s (%s:%d)\n", msg, __FILE__, __LINE__);      \
      return -1;                                                               \
    }                                                                          \
  } while (0)

static void run(const char *name, int (*fn)(void)) {
  printf("  %s\n", name);
  tests_run++;
  if (fn() != 0)
    tests_failed++;
}

/* The fixture directory currently pointed at by TETRISD_ROOT. */
static char g_fixture[64];

/**
 * Plants text as the .tetrishrc every reader will find, and returns 0.
 *
 * Called at the top of each case. text == NULL leaves the directory empty,
 * which is how "there is no rc file" is tested - a different answer from an
 * rc file with nothing in it.
 */
static int fixture(const char *text) {
  snprintf(g_fixture, sizeof(g_fixture), "/tmp/tetrish-rc-XXXXXX");
  if (mkdtemp(g_fixture) == NULL)
    return -1;

  if (text != NULL) {
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/%s", g_fixture, RC_PATH);
    FILE *f = fopen(path, "w");
    if (f == NULL)
      return -1;
    int ok = fputs(text, f) >= 0;
    fclose(f);
    if (!ok)
      return -1;
  }
  /* The snapshot is per process and this one is about to point somewhere
   * new, which is exactly what rc_reload() is for. */
  rc_reload();
  return setenv("TETRISD_ROOT", g_fixture, 1);
}

static void fixture_free(void) {
  char path[PATH_MAX];
  snprintf(path, sizeof(path), "%s/%s", g_fixture, RC_PATH);
  unlink(path);
  rmdir(g_fixture);
  unsetenv("TETRISD_ROOT");
  rc_reload();
}

/* --- rc_get(), which is the whole reader ----------------------------- */

static int test_rc_get_finds_a_key(void) {
  CHECK(fixture("# a comment\n"
                "PATH = /usr/bin:/bin\n"
                "tetrislogd -e &\n"
                "listen_port=6001\n"
                "  log_level   =   error   \n") == 0,
        "create fixture");

  char port[16], level[16], absent[16];
  int found_port = rc_get("listen_port", NULL, port, sizeof(port));
  int found_level = rc_get("log_level", NULL, level, sizeof(level));
  int missing = rc_get("listen_prot", "fallback", absent, sizeof(absent));
  fixture_free();

  CHECK(found_port == 1, "rc_get did not find a key written without spaces");
  CHECK(strcmp(port, "6001") == 0, "rc_get kept the spacing around '='");
  CHECK(found_level == 1, "rc_get did not find a padded key");
  CHECK(strcmp(level, "error") == 0, "rc_get did not trim the value");
  /* A comment, a PATH line and a bare command are all in that file: a reader
   * asking for its own key must never see another reader's line, or the
   * shell's. */
  CHECK(missing == 0, "rc_get invented a value for an absent key");
  CHECK(strcmp(absent, "fallback") == 0,
        "rc_get did not apply the caller's fallback to an absent key");
  return 0;
}

static int test_rc_get_last_assignment_wins(void) {
  CHECK(fixture("listen_port = 6001\n"
                "listen_port = 6002\n") == 0,
        "create fixture");

  char value[16];
  int found = rc_get("listen_port", NULL, value, sizeof(value));
  fixture_free();

  /* An operator appending a line to the bottom of the file expects the bottom
   * line to be the one in force. */
  CHECK(found == 1, "rc_get lost a duplicated key");
  CHECK(strcmp(value, "6002") == 0, "rc_get took the first value, not the last");
  return 0;
}

static int test_rc_get_reports_a_value_it_cannot_fit(void) {
  CHECK(fixture("log_ipc = a-path-far-longer-than-the-buffer\n") == 0,
        "create fixture");

  char tiny[8];
  int result = rc_get("log_ipc", "short", tiny, sizeof(tiny));
  fixture_free();

  /* Silently truncating a socket path is how two processes end up bound to
   * different sockets and neither says anything. */
  CHECK(result == -1, "rc_get truncated a value into a short buffer");
  CHECK(strcmp(tiny, "short") == 0,
        "rc_get left a half-copied value where the fallback belongs");
  return 0;
}

static int test_missing_file_is_not_an_absent_key(void) {
  CHECK(fixture(NULL) == 0, "create fixture");

  char value[16];
  int no_file = rc_get("listen_port", NULL, value, sizeof(value));
  fixture_free();

  CHECK(fixture("log_level = debug\n") == 0, "create fixture");
  int absent = rc_get("listen_port", NULL, value, sizeof(value));
  fixture_free();

  /* The login path refuses to authenticate when nobody wrote the file, but
   * runs happily on defaults when the file simply says nothing about a key.
   * One return value cannot serve both. */
  CHECK(no_file == RC_NO_FILE, "a missing rc file read as an absent key");
  CHECK(absent == 0, "an absent key read as a missing file");
  return 0;
}

/* --- the readers built on it ------------------------------------------- */

static int test_defaults_stand_without_a_file(void) {
  CHECK(fixture(NULL) == 0, "create fixture");

  tdb_runner_opts_t db;
  tdb_runner_opts_default(&db);
  int db_loaded = tdb_runner_opts_load(&db);

  logd_opts_t log;
  logd_opts_default(&log);
  int log_loaded = logd_load_rc(&log);
  fixture_free();

  CHECK(db_loaded == 0, "the db loader refused a checkout with no rc file");
  CHECK(strcmp(db.dir, "var/db") == 0, "db_dir default");
  CHECK(strcmp(db.ipc, "var/run/tetrisdb.sock") == 0, "db_ipc default");
  CHECK(db.sessions == 16, "db_sessions default");
  CHECK(strcmp(db.jar, "db/dist/simpledb.jar") == 0, "db_jar default");
  CHECK(strcmp(db.java, "java") == 0, "db_java default");

  CHECK(log_loaded == 0, "the log loader refused a checkout with no rc file");
  CHECK(strcmp(log.log_path, "var/log/tetrisd.log") == 0, "log_path default");
  CHECK(strcmp(log.socket_path, "var/run/tetrislogd.sock") == 0,
        "log_ipc default");
  CHECK(log.min_level == LOG_DEBUG, "log_level default");
  CHECK(log.summary_secs == 30, "log_summary_secs default");
  CHECK(log.db_enable == 0, "log_db default");
  CHECK(strcmp(log.db.dir, "var/db_log") == 0, "log_db_dir default");
  CHECK(log.db.queue_cap == 256, "log_db_queue default");

  CHECK(TAUTH_DEFAULT_MAX_ATTEMPTS == 5, "auth_max_attempts default");
  CHECK(TAUTH_DEFAULT_TOKEN_TTL == 604800, "auth_token_ttl default");
  CHECK(TAUTH_DEFAULT_PBKDF2_ITERS == 600000, "auth_pbkdf2_iters default");
  return 0;
}

static int test_every_namespace_overlays(void) {
  CHECK(fixture("db_dir = data\n"
                "db_ipc = run/db.sock\n"
                "db_sessions = 254\n"
                "db_jar = simpledb.jar\n"
                "db_java = /usr/bin/java\n"
                "db_timeout = 60000\n"
                "auth_max_attempts = 100\n"
                "auth_token_ttl = 31536000\n"
                "auth_pbkdf2_iters = 10000000\n"
                "log_path = -\n"
                "log_ipc = run/log.sock\n"
                "log_level = error\n"
                "log_send_attempts = 1000\n"
                "log_summary_secs = 3600\n"
                "log_db = yes\n"
                "log_db_dir = logs\n"
                "log_db_jar = simpledb.jar\n"
                "log_db_java = /usr/bin/java\n"
                "log_db_queue = 1\n") == 0,
        "create fixture");

  tdb_runner_opts_t db;
  tdb_runner_opts_default(&db);
  int db_loaded = tdb_runner_opts_load(&db);

  logd_opts_t log;
  logd_opts_default(&log);
  int log_loaded = logd_load_rc(&log);

  int auth_ok = tauth_rc_validate();
  fixture_free();

  /* Each reader took its own namespace out of one file and was untroubled by
   * the other two. */
  CHECK(db_loaded == 0, "the db loader rejected settled bounds");
  CHECK(strcmp(db.dir, "data") == 0, "db_dir overlay");
  CHECK(strcmp(db.ipc, "run/db.sock") == 0, "db_ipc overlay");
  CHECK(db.sessions == 254, "db_sessions upper bound");
  CHECK(strcmp(db.jar, "simpledb.jar") == 0, "db_jar overlay");
  CHECK(strcmp(db.java, "/usr/bin/java") == 0, "db_java overlay");

  CHECK(log_loaded == 0, "the log loader rejected settled bounds");
  CHECK(strcmp(log.log_path, "-") == 0, "log_path overlay");
  CHECK(strcmp(log.socket_path, "run/log.sock") == 0, "log_ipc overlay");
  CHECK(log.min_level == LOG_ERROR, "log_level overlay");
  CHECK(log.summary_secs == 3600, "log_summary_secs upper bound");
  CHECK(log.db_enable == 1, "log_db overlay");
  CHECK(strcmp(log.db.dir, "logs") == 0, "log_db_dir overlay");
  CHECK(log.db.queue_cap == 1, "log_db_queue lower bound");

  CHECK(auth_ok == 0, "the auth validator rejected settled upper bounds");
  return 0;
}

static int db_rejects(const char *line) {
  if (fixture(line) != 0)
    return 0;
  tdb_runner_opts_t opts;
  tdb_runner_opts_default(&opts);
  int rejected = tdb_runner_opts_load(&opts) < 0;
  fixture_free();
  return rejected;
}

static int auth_rejects(const char *line) {
  if (fixture(line) != 0)
    return 0;
  int rejected = tauth_rc_validate() < 0;
  fixture_free();
  return rejected;
}

static int log_rejects(const char *line) {
  if (fixture(line) != 0)
    return 0;
  logd_opts_t opts;
  logd_opts_default(&opts);
  int rejected = logd_load_rc(&opts) < 0;
  fixture_free();
  return rejected;
}

static int test_invalid_values(void) {
  static const char *const bad_db[] = {
      "db_dir =\n",          "db_ipc =\n",         "db_sessions = 0\n",
      "db_sessions = 255\n", "db_jar =\n",         "db_java =\n",
      "db_timeout = 99\n",   "db_timeout = 60001\n",
  };
  static const char *const bad_auth[] = {
      "auth_max_attempts = 0\n",       "auth_max_attempts = 101\n",
      "auth_token_ttl = 59\n",         "auth_token_ttl = 31536001\n",
      "auth_pbkdf2_iters = 0\n",       "auth_pbkdf2_iters = 10000001\n",
  };
  static const char *const bad_log[] = {
      "log_path =\n",           "log_ipc =\n",
      "log_level = verbose\n",  "log_send_attempts = 0\n",
      "log_send_attempts = 1001\n",
      "log_summary_secs = -1\n", "log_summary_secs = 3601\n",
      "log_summary_secs = 30s\n",
      "log_db = maybe\n",       "log_db_dir =\n",
      "log_db_jar =\n",         "log_db_java =\n",
      "log_db_queue = 0\n",     "log_db_queue = 12records\n",
  };

  for (size_t i = 0; i < sizeof(bad_db) / sizeof(bad_db[0]); i++)
    CHECK(db_rejects(bad_db[i]), "invalid db_ directive accepted");
  for (size_t i = 0; i < sizeof(bad_auth) / sizeof(bad_auth[0]); i++)
    CHECK(auth_rejects(bad_auth[i]), "invalid auth_ directive accepted");
  for (size_t i = 0; i < sizeof(bad_log) / sizeof(bad_log[0]); i++)
    CHECK(log_rejects(bad_log[i]), "invalid log_ directive accepted");

  /* A key nobody reads is nobody's error. It reaches no reader, so no reader
   * can refuse it - which is why the sample below is checked as a whole. */
  CHECK(!db_rejects("db_typo = 1\n"), "an unread db_ key was refused");
  CHECK(!log_rejects("log_typo = 1\n"), "an unread log_ key was refused");
  return 0;
}

static int socket_path_result(int is_log, size_t len) {
  char value[sizeof(((struct sockaddr_un *)0)->sun_path) + 1];
  memset(value, 's', len);
  value[len] = '\0';

  char line[sizeof(value) + 32];
  snprintf(line, sizeof(line), "%s = %s\n", is_log ? "log_ipc" : "db_ipc",
           value);

  if (fixture(line) != 0)
    return -1;
  int result;
  if (is_log) {
    logd_opts_t opts;
    logd_opts_default(&opts);
    result = logd_load_rc(&opts);
  } else {
    tdb_runner_opts_t opts;
    tdb_runner_opts_default(&opts);
    result = tdb_runner_opts_load(&opts);
  }
  fixture_free();
  return result;
}

static int test_socket_path_bounds(void) {
  size_t cap = sizeof(((struct sockaddr_un *)0)->sun_path);
  CHECK(socket_path_result(0, cap - 1) == 0,
        "db_ipc rejected the longest usable socket path");
  CHECK(socket_path_result(0, cap) < 0,
        "db_ipc accepted a socket path that cannot fit");
  CHECK(socket_path_result(1, cap - 1) == 0,
        "log_ipc rejected the longest usable socket path");
  CHECK(socket_path_result(1, cap) < 0,
        "log_ipc accepted a socket path that cannot fit");
  return 0;
}

/* Copies sample.tetrishrc into a fixture and runs every reader over it. The
 * sample is what an operator starts from, so a value no reader accepts is a
 * broken checkout rather than a broken test. */
static int test_sample_is_usable(void) {
  FILE *src = fopen("sample.tetrishrc", "r");
  CHECK(src != NULL, "sample.tetrishrc is readable");

  char text[8192];
  size_t n = fread(text, 1, sizeof(text) - 1, src);
  fclose(src);
  text[n] = '\0';
  CHECK(n > 0 && n < sizeof(text) - 1, "sample.tetrishrc fits the buffer");

  CHECK(fixture(text) == 0, "create fixture");
  tdb_runner_opts_t db;
  tdb_runner_opts_default(&db);
  int db_loaded = tdb_runner_opts_load(&db);
  logd_opts_t log;
  logd_opts_default(&log);
  int log_loaded = logd_load_rc(&log);
  int auth_ok = tauth_rc_validate();
  char port[16];
  int has_port = rc_get("listen_port", NULL, port, sizeof(port));
  fixture_free();

  CHECK(db_loaded == 0, "sample has an invalid db_ value");
  CHECK(log_loaded == 0, "sample has an invalid log_ value");
  CHECK(auth_ok == 0, "sample has an invalid auth_ value");
  CHECK(has_port == 1, "sample no longer sets listen_port");
  return 0;
}

static int wait_for_exit(pid_t pid, int *status) {
  struct timespec pause = {.tv_sec = 0, .tv_nsec = 10000000};
  for (int i = 0; i < 200; i++) {
    pid_t done = waitpid(pid, status, WNOHANG);
    if (done == pid)
      return 0;
    if (done < 0)
      return -1;
    nanosleep(&pause, NULL);
  }
  kill(pid, SIGKILL);
  waitpid(pid, status, 0);
  return -1;
}

static int test_invalid_log_config_refuses_startup(void) {
  char root[PATH_MAX];
  CHECK(getcwd(root, sizeof(root)) != NULL, "get repo working directory");
  char binary[PATH_MAX];
  CHECK(snprintf(binary, sizeof(binary), "%s/bin/tetrislogd", root) <
            (int)sizeof(binary),
        "tetrislogd path fits");

  CHECK(fixture("log_level = verbose\n") == 0, "create fixture");

  pid_t pid = fork();
  if (pid == 0) {
    char *const argv[] = {binary, NULL};
    execv(binary, argv);
    _exit(127);
  }

  int status = 0;
  int exited = pid < 0 ? -1 : wait_for_exit(pid, &status);
  fixture_free();

  CHECK(pid >= 0, "fork tetrislogd");
  CHECK(exited == 0, "invalid config left tetrislogd running");
  CHECK(WIFEXITED(status) && WEXITSTATUS(status) != 0,
        "invalid config did not make tetrislogd refuse startup");
  return 0;
}

int main(void) {
  printf("test_rc\n");
  run("rc_get finds a key", test_rc_get_finds_a_key);
  run("rc_get: last assignment wins", test_rc_get_last_assignment_wins);
  run("rc_get reports a value it cannot fit",
      test_rc_get_reports_a_value_it_cannot_fit);
  run("a missing file is not an absent key",
      test_missing_file_is_not_an_absent_key);
  run("defaults stand without a file", test_defaults_stand_without_a_file);
  run("every namespace overlays", test_every_namespace_overlays);
  run("invalid values", test_invalid_values);
  run("socket path bounds", test_socket_path_bounds);
  run("sample is usable", test_sample_is_usable);
  run("invalid log config refuses startup",
      test_invalid_log_config_refuses_startup);
  printf("%d test(s), %d failed\n", tests_run, tests_failed);
  return tests_failed == 0 ? 0 : 1;
}
