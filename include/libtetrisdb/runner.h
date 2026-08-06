#ifndef LIBTETRISDB_RUNNER_H
#define LIBTETRISDB_RUNNER_H

/*
 * runner.h - starting the shared SocketRunner, and knowing when it is up.
 *
 * The other half of libtetrisdb/socket.h. That header connects to a runner;
 * this one puts a runner there to connect to. They are separate headers
 * because they have separate callers: every session process connects, exactly
 * one one-shot command starts.
 *
 *
 * MECHANICS HERE, POLICY IN THE CALLER
 *
 * This is the line, and it is the whole design of this file. What lives here
 * is what "start a SocketRunner" means to anyone, ever: the argv, the fork,
 * the detach, and waiting for it to answer. What stays in bin/tetrisdb is
 * everything that is true only of a tetriSH installation - the flock on
 * <db_dir>/.runner.lock, refusing when catalog.txt already declares a table
 * named log, recreating libtetrisauth's registration semaphore, creating the
 * tables, provisioning the JWT secret, unlinking the stale socket, the exit
 * codes and the operator's report. See docs/adr/0002 for the full ordering.
 *
 * A library that knew any of that would be a library that only tetriSH can
 * use, and the reason to bring the spawn in here rather than leave it in the
 * launcher is exactly ADR 0001's: resolving and validating the java/jar pair
 * has to be shared with tdb_start(), or the version trap gets two homes again.
 *
 * NOTHING HERE MAY BE CACHED. tdb_runner_wait() decides what an operator is
 * told and what a one-shot command exits with. It gates nothing, and no
 * component may hold state describing whether the runner is reachable: a
 * probe's answer expires immediately, and code that remembers it can refuse a
 * login that would have worked. Reachability is discovered by the login that
 * needs it, every time (#52 decision 6, tetrisauth.h).
 */

#include <limits.h>
#include <sys/types.h>

/* Complete db_ namespace, kept beside the parser that owns its meaning.
 * NULL-terminated so validators and drift tests cannot disagree about a
 * separately maintained count. */
extern const char *const tdb_rc_keys[];

/* How to start a runner. Fixed buffers so an rc-file overlay can rewrite a
 * field in place, matching tdb_opts_t and tdb_socket_opts_t. */
typedef struct {
    char dir[PATH_MAX];  /* data directory holding catalog.txt and *.dat  */
    char jar[PATH_MAX];  /* simpledb.jar to put on the classpath          */
    char java[PATH_MAX]; /* java binary, resolved through PATH            */
    char ipc[PATH_MAX];  /* unix socket to bind (the db_ipc rc key)       */
    int  sessions;       /* concurrent sessions served; 0 = 16, the default */
    int  recover;        /* run the startup recovery pass; see below      */
} tdb_runner_opts_t;

/*
 * Seed *opts with the built-in defaults: db/dist/simpledb.jar, "java",
 * var/run/tetrisdb.sock, 16 sessions, recovery on.
 *
 * Unlike tdb_opts_default(), dir defaults to var/db. The one-shot launcher
 * protects that directory with an inherited flock and refuses a catalog that
 * declares tetrislogd's table, so its two guards replace the pipe module's
 * need to leave ownership unnamed.
 *
 * RECOVERY DEFAULTS ON AND SHOULD STAY ON. SimpleDB flushes a transaction's
 * pages before writing its commit record, so a crash in that window leaves
 * pages on disk belonging to a transaction that never committed, and the
 * startup pass undoes exactly those. It is a no-op on a clean log. The field
 * exists because SimpleDB's write-ahead log is a file named "log" in the
 * CURRENT DIRECTORY, shared by every runner started from the same place - so a
 * test that creates a fresh table each run recovers a previous run's records
 * onto it. That is a test's problem, not an operator's.
 */
void tdb_runner_opts_default(tdb_runner_opts_t *opts);

/* Overlay db_ directives from rc_path onto *opts. Other namespaces are
 * ignored. Returns rc_load()'s directive count, or -1 when the file is
 * missing, a db_ value is invalid, or an unknown db_ key is present.
 *
 * The update is transactional: *opts is unchanged on failure. db_timeout is
 * validated here even though the launcher does not consume it, because this
 * module owns the complete db_ namespace and bin/tetrisdb is its validator. */
int tdb_runner_opts_load(const char *rc_path, tdb_runner_opts_t *opts)
    __attribute__((warn_unused_result));

/*
 * Fork, detach and exec the runner. Returns its pid, or -1 (message on stderr)
 * with no child left behind.
 *
 * Returning rather than exec'ing in place is what lets the caller hold a lock
 * across the start: A FILE LOCK HELD BY THE CALLER IS INHERITED BY THE JVM, so
 * the lock lives exactly as long as the runner does, with no cleanup path to
 * get wrong. That is ADR 0002's central trick, and it costs two rules here:
 * the caller's lock fd must not be FD_CLOEXEC, and it must not be fd 0, 1 or 2
 * (which this replaces).
 *
 * err_fd, if >= 0, becomes the child's stderr - the runner reports "listening
 * on ..." and any operator message there, and the caller decides whether that
 * is a log file or the terminal. stdin and stdout go to /dev/null: SocketRunner
 * writes nothing to stdout (per-connection output goes to the connection), and
 * a JVM holding the launcher's terminal open outlives the command that started
 * it.
 *
 * The child is NOT reaped here and does not become a zombie the caller must
 * care about: it is setsid'd and outlives the caller, which exits.
 *
 * Refuses before forking if the jar is unreadable, java does not run, or the
 * catalog does not exist. The last one is not a courtesy: a runner reads
 * catalog.txt once at startup and never again, so a table created afterwards
 * is invisible until the next restart, and starting without one at all is
 * never what the caller meant.
 */
pid_t tdb_runner_spawn(const tdb_runner_opts_t *opts, int err_fd);

/*
 * Wait until the runner answers on ipc, or fail. Returns 0 when a connect
 * succeeds, -1 on timeout or if the child died first (message on stderr,
 * naming the JDK-mismatch trap when the child exited immediately).
 *
 * pid may be -1 when the caller does not have one (a `check` verb asking
 * whether SOMEBODY's runner is serving). When it is a real pid and the child
 * has died, it is reaped here and the pid is no longer the caller's to wait
 * on; otherwise the child is untouched.
 *
 * timeout_ms <= 0 means the 10 s default, which is a cold JVM plus recovery
 * with room to spare.
 *
 * A bare connect, not a greeting: the greeting only arrives when a session
 * slot is free, so waiting for one would report a busy runner as a dead one.
 * The connect costs the runner one accept and an immediate EOF.
 */
int tdb_runner_wait(const char *ipc, pid_t pid, int timeout_ms);

#endif /* LIBTETRISDB_RUNNER_H */
