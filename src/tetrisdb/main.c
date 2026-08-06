/*
 * tetrisdb - launch and provision the shared SocketRunner.
 *
 * Phase 4 (#52, amended by #58 and #60). The decision is recorded in
 * docs/adr/0002-starting-the-shared-socketrunner.md; the ordering and the full
 * step list are in docs/libtetrisauth.md.
 *
 * One-shot, three verbs, not a daemon and not run under dspawn:
 *
 *   tetrisdb start   preflight, spawn the JVM, wait for readiness, report, exit
 *   tetrisdb check   is a runner serving var/db right now?  exit 0/1, one line
 *   tetrisdb stop    SIGTERM the runner named by the lockfile
 *
 * The two things most easily got wrong, both recorded in ADR 0002:
 *
 *   - The flock on <db_dir>/.runner.lock is HELD ACROSS THE FORK AND EXEC, so
 *     the JVM owns it for exactly its own lifetime with no cleanup path to get
 *     wrong. Without it, running start twice reaches the two-JVM corruption
 *     case with no error anywhere, because SocketRunner.bind() unlinks a live
 *     runner's socket. A connect() probe is not a substitute: it races, and it
 *     guards the socket rather than the directory.
 *   - Step 8's readiness poll gates NOTHING. It decides what is logged and
 *     what is returned. Nothing in the system may cache runner health.
 *
 * The name is already slightly a lie: steps 3, 4 and 5 provision libtetrisauth's
 * resources, not the database's. Not renamed, deliberately - churn across the
 * ADR, the rc line and #60's reader table for zero behaviour change.
 */

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <semaphore.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "libcommon/logmsg.h"
#include "libcommon/rc.h"
#include "libtetrisauth/config.h"
#include "libtetrisauth/provision.h"
#include "libtetrisdb/runner.h"
#include "libtetrisdb/schema.h"

#define REG_SEM_NAME "/tetrish_register"
#define RUNNER_ERR_PATH "var/log/tetrisdb.err"
#define LOG_SOCKET_PATH "var/run/tetrislogd.sock"

static void report(log_level_t level, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));

static void report(log_level_t level, const char *fmt, ...) {
  va_list ap;
  va_list log_ap;

  va_start(ap, fmt);
  va_copy(log_ap, ap);
  fprintf(stderr, "tetrisdb: ");
  vfprintf(stderr, fmt, ap);
  fputc('\n', stderr);
  (void)log_vsend(level, fmt, log_ap);
  va_end(log_ap);
  va_end(ap);
}

/* The lock has to exist before tdb_ensure_table() creates the table, so its
 * directory is the one small piece of step 1 that may need creating. */
static int mkdir_p(const char *path) {
  char buf[PATH_MAX];

  if (snprintf(buf, sizeof buf, "%s", path) >= (int)sizeof buf) {
    report(LOG_ERROR, "database directory path is too long: %s", path);
    return -1;
  }

  for (char *p = buf + 1; *p != '\0'; p++) {
    if (*p != '/')
      continue;
    *p = '\0';
    if (mkdir(buf, 0750) != 0 && errno != EEXIST) {
      report(LOG_ERROR, "mkdir %s: %s", buf, strerror(errno));
      return -1;
    }
    *p = '/';
  }
  if (mkdir(buf, 0750) != 0 && errno != EEXIST) {
    report(LOG_ERROR, "mkdir %s: %s", buf, strerror(errno));
    return -1;
  }

  struct stat st;
  if (stat(buf, &st) != 0 || !S_ISDIR(st.st_mode)) {
    report(LOG_ERROR, "%s is not a directory", buf);
    return -1;
  }
  return 0;
}

static int acquire_lock(const char *db_dir, char *path, size_t pathlen) {
  if (mkdir_p(db_dir) != 0)
    return -1;
  if (snprintf(path, pathlen, "%s/.runner.lock", db_dir) >= (int)pathlen) {
    report(LOG_ERROR, "runner lock path is too long for %s", db_dir);
    return -1;
  }

  int opened = open(path, O_RDWR | O_CREAT, 0640);
  if (opened < 0) {
    report(LOG_ERROR, "open %s: %s", path, strerror(errno));
    return -1;
  }

  /* tdb_runner_spawn() replaces fd 0, 1 and 2 in the child. Duplicate low
   * descriptors before locking so the inherited open file description cannot
   * accidentally become stdin, stdout or stderr. F_DUPFD does not add
   * FD_CLOEXEC, which is equally load-bearing here. */
  int fd = opened;
  if (fd <= STDERR_FILENO) {
    fd = fcntl(opened, F_DUPFD, STDERR_FILENO + 1);
    close(opened);
    if (fd < 0) {
      report(LOG_ERROR, "duplicate %s: %s", path, strerror(errno));
      return -1;
    }
  }

  /* A socket probe is not a substitute. It races, and two runners using two
   * socket paths can still corrupt this one directory. The JVM inherits this
   * open file description, so the kernel releases the lock exactly when the
   * runner dies, including after SIGKILL. See ADR 0002. */
  if (flock(fd, LOCK_EX | LOCK_NB) != 0) {
    report(LOG_ERROR, "%s is locked - a runner already owns %s", path, db_dir);
    close(fd);
    return -1;
  }

  /* Once the lock is ours, any old pid is necessarily stale. Clear it before
   * preflight so the file names an owner exactly when one exists. A duplicate
   * start never reaches this line and therefore cannot erase the live pid. */
  if (ftruncate(fd, 0) != 0 || lseek(fd, 0, SEEK_SET) < 0 || fsync(fd) != 0) {
    report(LOG_ERROR, "clear %s: %s", path, strerror(errno));
    close(fd);
    return -1;
  }
  return fd;
}

/* Catalog lines are `name (columns...)`. Match the table token exactly, so a
 * harmless table named `logmeta` is not mistaken for tetrislogd's `log`. */
static int catalog_declares_log(const char *db_dir) {
  char path[PATH_MAX];
  tdb_catalog_path(path, sizeof path, db_dir);

  FILE *file = fopen(path, "r");
  if (file == NULL) {
    if (errno == ENOENT)
      return 0;
    report(LOG_ERROR, "open %s: %s", path, strerror(errno));
    return -1;
  }

  char line[1024];
  int found = 0;
  while (!found && fgets(line, sizeof line, file) != NULL) {
    char *start = line;
    while (*start == ' ' || *start == '\t')
      start++;
    char *paren = strchr(start, '(');
    if (paren == NULL)
      continue;
    char *end = paren;
    while (end > start && (end[-1] == ' ' || end[-1] == '\t'))
      end--;
    found = end - start == 3 && memcmp(start, "log", 3) == 0;
  }
  if (ferror(file)) {
    report(LOG_ERROR, "read %s: %s", path, strerror(errno));
    fclose(file);
    return -1;
  }
  fclose(file);
  return found;
}

static int recreate_registration_semaphore(void) {
  if (sem_unlink(REG_SEM_NAME) != 0 && errno != ENOENT) {
    report(LOG_ERROR, "sem_unlink(%s): %s", REG_SEM_NAME, strerror(errno));
    return -1;
  }

  sem_t *sem = sem_open(REG_SEM_NAME, O_CREAT | O_EXCL, 0600, 1);
  if (sem == SEM_FAILED) {
    report(LOG_ERROR, "sem_open(%s): %s", REG_SEM_NAME, strerror(errno));
    return -1;
  }
  sem_close(sem);
  return 0;
}

static int record_pid(int lock_fd, const char *lock_path, pid_t pid) {
  char text[64];
  int len = snprintf(text, sizeof text, "%ld\n", (long)pid);

  if (ftruncate(lock_fd, 0) != 0 || lseek(lock_fd, 0, SEEK_SET) < 0) {
    report(LOG_ERROR, "write %s: %s", lock_path, strerror(errno));
    return -1;
  }
  size_t written = 0;
  while (written < (size_t)len) {
    ssize_t n = write(lock_fd, text + written, (size_t)len - written);
    if (n < 0) {
      if (errno == EINTR)
        continue;
      report(LOG_ERROR, "write %s: %s", lock_path, strerror(errno));
      return -1;
    }
    if (n == 0) {
      report(LOG_ERROR, "write %s: wrote zero bytes", lock_path);
      return -1;
    }
    written += (size_t)n;
  }
  if (fsync(lock_fd) != 0) {
    report(LOG_ERROR, "write %s: %s", lock_path, strerror(errno));
    return -1;
  }
  return 0;
}

static void clear_pid(int lock_fd, const char *lock_path) {
  if (ftruncate(lock_fd, 0) != 0 || lseek(lock_fd, 0, SEEK_SET) < 0 ||
      fsync(lock_fd) != 0)
    report(LOG_ERROR, "clear %s after failed start: %s", lock_path,
           strerror(errno));
}

static void stop_failed_child(pid_t pid) {
  if (pid <= 0)
    return;
  (void)kill(pid, SIGTERM);

  struct timespec pause = {.tv_sec = 0, .tv_nsec = 50000000};
  for (int i = 0; i < 100; i++) {
    pid_t done = waitpid(pid, NULL, WNOHANG);
    if (done == pid || (done < 0 && errno == ECHILD))
      return;
    nanosleep(&pause, NULL);
  }

  (void)kill(pid, SIGKILL);
  while (waitpid(pid, NULL, 0) < 0 && errno == EINTR)
    ;
}

static int start(void) {
  tdb_runner_opts_t opts;
  tdb_runner_opts_default(&opts);

  /* Configuration is the only work before the lock. A typo must not create a
   * lock file, reset a live semaphore, provision a secret or unlink a socket. */
  if (tdb_runner_opts_load(RC_PATH, &opts) < 0 ||
      tauth_rc_validate(RC_PATH) < 0)
    return 1;

  (void)log_open(LOG_SOCKET_PATH);

  char lock_path[PATH_MAX];
  int lock_fd = acquire_lock(opts.dir, lock_path, sizeof lock_path);
  if (lock_fd < 0)
    goto fail;

  int has_log = catalog_declares_log(opts.dir);
  if (has_log != 0) {
    if (has_log > 0)
      report(LOG_ERROR,
             "%s/catalog.txt declares table 'log', which belongs to "
             "tetrislogd's separate runner",
             opts.dir);
    goto fail_locked;
  }

  if (recreate_registration_semaphore() != 0)
    goto fail_locked;

  if (tdb_ensure_table(opts.dir, TETRISAUTH_DB_TABLE,
                       TETRISAUTH_DB_SCHEMA) != 0) {
    report(LOG_ERROR, "could not provision table '%s' in %s",
           TETRISAUTH_DB_TABLE, opts.dir);
    goto fail_locked;
  }

  char secret_err[256];
  if (tauth_secret_provision(".", secret_err, sizeof secret_err) != 0) {
    report(LOG_ERROR, "cannot provision auth/jwt_secret: %s", secret_err);
    goto fail_locked;
  }

  if (unlink(opts.ipc) != 0 && errno != ENOENT) {
    report(LOG_ERROR, "unlink stale socket %s: %s", opts.ipc, strerror(errno));
    goto fail_locked;
  }

  int err_fd = open(RUNNER_ERR_PATH, O_WRONLY | O_CREAT | O_APPEND, 0640);
  if (err_fd < 0) {
    report(LOG_ERROR, "open %s: %s", RUNNER_ERR_PATH, strerror(errno));
    goto fail_locked;
  }

  pid_t pid = tdb_runner_spawn(&opts, err_fd);
  close(err_fd);
  if (pid < 0) {
    report(LOG_ERROR, "runner did not start; see %s", RUNNER_ERR_PATH);
    goto fail_locked;
  }

  if (record_pid(lock_fd, lock_path, pid) != 0) {
    stop_failed_child(pid);
    clear_pid(lock_fd, lock_path);
    goto fail_locked;
  }

  if (tdb_runner_wait(opts.ipc, pid, 0) != 0) {
    stop_failed_child(pid);
    (void)unlink(opts.ipc);
    clear_pid(lock_fd, lock_path);
    report(LOG_ERROR, "runner failed readiness; see %s", RUNNER_ERR_PATH);
    goto fail_locked;
  }

  report(LOG_INFO, "started runner pid=%ld socket=%s sessions=%d",
         (long)pid, opts.ipc, opts.sessions);
  close(lock_fd); /* the JVM's inherited descriptor keeps the lock held */
  log_close();
  return 0;

fail_locked:
  close(lock_fd);
fail:
  log_close();
  return 1;
}

int main(int argc, char **argv) {
  if (argc != 2) {
    fprintf(stderr, "usage: tetrisdb {start|check|stop}\n");
    return 2;
  }

  if (strcmp(argv[1], "start") == 0)
    return start();
  if (strcmp(argv[1], "check") == 0 || strcmp(argv[1], "stop") == 0) {
    fprintf(stderr, "tetrisdb %s: not implemented\n", argv[1]);
    return 1;
  }

  fprintf(stderr, "tetrisdb: unknown command '%s'\n", argv[1]);
  return 2;
}
