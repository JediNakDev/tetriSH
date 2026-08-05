/*
 * tetrisdb - launch and provision the shared SocketRunner. STUB.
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

#include <stdio.h>
#include <string.h>

int main(int argc, char **argv)
{
    if (argc != 2) {
        fprintf(stderr, "usage: tetrisdb {start|check|stop}\n");
        return 2;
    }

    if (strcmp(argv[1], "start") == 0 ||
        strcmp(argv[1], "check") == 0 ||
        strcmp(argv[1], "stop")  == 0) {
        fprintf(stderr, "tetrisdb %s: not implemented\n", argv[1]);
        return 1;
    }

    fprintf(stderr, "tetrisdb: unknown command '%s'\n", argv[1]);
    return 2;
}
