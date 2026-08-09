/**
 * @file history.c
 * @brief One row per finished round, written to the `history` table.
 *
 * Called from src/tetrisd/session.c's game-over branch. Uses libtetrisdb's
 * socket transport directly, the same one libtetrisauth/account.c uses for
 * `user`, rather than a library of its own: one function with one caller.
 *
 * THERE IS ONE WRITER PER GAME BUT MANY WRITERS AT ONCE. Every session is its
 * own process, and a room's players top out within a tick or two of each
 * other, so the concurrent case is the ORDINARY case here rather than a rare
 * race. Two guards, both taken from account.c because the hazard is the same
 * one libtetrisauth/provision.h documents:
 *
 *   - The transaction makes the max(id) scan hold its locks until the insert
 *     that uses the answer commits. Outside one, the id is a probe whose
 *     answer expires before it is used.
 *   - The semaphore is what actually makes ids distinct. SimpleDB's
 *     HeapFile.insertTuple appends a brand new page when every existing page
 *     is full, and a fresh page carries no lock anyone conflicts with, so two
 *     concurrent inserts can both commit with no deadlock and no error. The
 *     transaction alone does not close that hole.
 *
 * BEST EFFORT IS THE CONTRACT, AND IT BOUNDS THE GUARDS. Nothing above this
 * can act on a failure, so every exit is a log line. That is also why the wait
 * for a turn is one second rather than account.c's five: this runs inside
 * session_main()'s poll loop, where the budget is spent by a player whose
 * board is already finished but whose room is still live. Losing one row beats
 * stalling a live client, which is the opposite of the trade registration
 * makes.
 */

#include <errno.h>
#include <fcntl.h>
#include <semaphore.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "libtetrisdb/schema.h"
#include "libtetrisdb/socket/conf.h"
#include "libtetrisdb/socket/db.h"
#include "libtetrisutil/limits.h"
#include "libtetrisutil/logmsg.h"
#include "libtetrisutil/rc.h"
#include "tetrisd/history.h"

/** A select of one row plus SimpleDB's narration, which alone runs well past
 * a couple of hundred bytes. Matches account.c's BODY_MAX; an undersized
 * buffer reads back as "not a table" rather than as a wrong id. */
#define BODY_MAX 4096

/** How long to wait for a turn at the insert, in ms. Deliberately not an rc
 * key: see the file comment on why this is short. */
#define SEM_WAIT_MS 1000

/** One poll of the semaphore, jittered so a room that tops out together does
 * not re-collide on a fixed period. */
#define SEM_POLL_MIN_US 1000
#define SEM_POLL_SPAN_US 4000

/** A small N, because the socket's own deadline is the real bound, and a short
 * fixed backoff, because these transactions take single-digit milliseconds and
 * exponential backoff has no dynamic range at that scale. */
#define TXN_ATTEMPTS 3
#define TXN_BACKOFF_US 5000

/** A quoted username: two quotes, a NUL, and room for the doubling
 * tdb_quote() applies to any inner quote. */
#define QUOTED_MAX (MAX_PLAYER_NAME * 2 + 4)

/** xorshift seeded per process, for the poll jitter only. Mirrors account.c's:
 * not rand(), because this process also mints tokens and quietly sharing a
 * PRNG's state with anything cryptographic is a habit worth not having. */
static unsigned jitter_us(void)
{
    static unsigned state;

    if (state == 0)
        state = (unsigned)getpid() * 2654435761u + 1u;
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    return SEM_POLL_MIN_US + state % SEM_POLL_SPAN_US;
}

/** Opens the connection this call owns, from the rc-configured db socket.
 * Called once per history_report(). */
static tdb_socket_t *conn_open(void)
{
    tdb_socket_opts_t opts;

    tdb_socket_opts_default(&opts);
    (void)rc_get("db_ipc", TDB_DEFAULT_IPC, opts.sock, sizeof opts.sock);
    (void)rc_get_int("db_timeout", TDB_DEFAULT_TIMEOUT_MS, TDB_TIMEOUT_MIN_MS,
                     TDB_TIMEOUT_MAX_MS, &opts.timeout_ms);

    return tdb_socket_open(&opts);
}

/** sem_trywait in a jittered loop, bounded by SEM_WAIT_MS. Returns the
 * semaphore, or NULL when no turn came. NOT sem_wait(): an unbounded hang here
 * parks a session process inside its own poll loop. NOT sem_timedwait()
 * either, which macOS does not implement. */
static sem_t *sem_acquire(void)
{
    sem_t *sem = sem_open(HISTORY_SEM_NAME, O_CREAT, 0600, 1);
    if (sem == SEM_FAILED)
    {
        (void)log_send(LOG_DEBUG,
                       "history: sem_open(" HISTORY_SEM_NAME ") failed: %s",
                       strerror(errno));
        return NULL;
    }

    for (int waited_us = 0; waited_us < SEM_WAIT_MS * 1000;)
    {
        if (sem_trywait(sem) == 0)
            return sem;

        unsigned nap = jitter_us();
        usleep(nap);
        waited_us += (int)nap;
    }

    (void)log_send(LOG_DEBUG,
                   "history: no turn at " HISTORY_SEM_NAME " within %d ms",
                   SEM_WAIT_MS);
    sem_close(sem);
    return NULL;
}

/** Releases what sem_acquire() took. NULL is safe, so the caller needs no
 * branch on the path where no turn came. */
static void sem_release(sem_t *sem)
{
    if (sem == NULL)
        return;
    sem_post(sem);
    sem_close(sem);
}

/** Allocates an id and inserts the row, as one transaction on conn.
 * THE WHOLE TRANSACTION IS THE RETRY UNIT, never the insert alone: an aborted
 * transaction is gone, so resubmitting the insert by itself would run it
 * outside the scan that makes its id safe. Called per attempt by
 * history_report(). */
static tdb_status_t history_txn(tdb_socket_t *conn, const char *quoted,
                                int player_id, int score, int lines,
                                long long ts_start, long long ts_end)
{
    char body[BODY_MAX];
    char sql[512];
    tdb_status_t st;

    st = tdb_socket_exec(conn, "set transaction read write;", NULL, 0);
    if (st != TDB_OK)
        return st;

    st = tdb_socket_exec(conn, "select max(id) from " HISTORY_DB_TABLE ";",
                         body, sizeof body);
    if (st != TDB_OK)
        return st;

    long long id = tdb_next_id(body);
    if (id < 0)
    {
        (void)log_send(LOG_DEBUG,
                       "history: could not read max(id) from the reply");
        return TDB_ERROR;
    }

    snprintf(sql, sizeof sql,
             "insert into " HISTORY_DB_TABLE
             " values (%lld, %d, %s, %d, %d, %lld, %lld);",
             id, player_id, quoted, score, lines, ts_start, ts_end);

    st = tdb_socket_exec(conn, sql, NULL, 0);
    if (st != TDB_OK)
        return st;

    return tdb_socket_exec(conn, "commit;", NULL, 0);
}

void history_report(int player_id, const char *user_name, int score, int lines,
                    long long ts_start, long long ts_end)
{
    char quoted[QUOTED_MAX];
    tdb_quote(quoted, sizeof quoted, user_name);

    sem_t *sem = sem_acquire();
    if (sem == NULL)
    {
        (void)log_send(LOG_WARN,
                       "operation=history_report phase=complete status=%d",
                       TDB_TIMEOUT);
        return;
    }

    tdb_status_t st = TDB_IO;
    tdb_socket_t *conn = conn_open();

    if (conn == NULL)
    {
        (void)log_send(LOG_DEBUG, "history: the database is unreachable");
    }
    else
    {
        /* TDB_RETRY is a deadlock victim, not a defect: the statement is fine
         * and the runner is asking for it again. Treating it as an error is
         * exactly how a write gets dropped silently
         * (db/docs/c-daemon-integration.md section 4). */
        for (int attempt = 0; attempt < TXN_ATTEMPTS; attempt++)
        {
            st = history_txn(conn, quoted, player_id, score, lines, ts_start,
                             ts_end);
            if (st != TDB_RETRY)
                break;
            usleep(TXN_BACKOFF_US);
        }
        tdb_socket_close(conn);
    }

    sem_release(sem);

    (void)log_send(st == TDB_OK ? LOG_INFO : LOG_WARN,
                   "operation=history_report phase=complete status=%d", st);
}
