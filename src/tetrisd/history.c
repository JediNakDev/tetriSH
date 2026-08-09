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
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "libhtttp/htttp.h"
#include "libtetrisdb/schema.h"
#include "libtetrisdb/socket/conf.h"
#include "libtetrisdb/socket/db.h"
#include "libtetrissh/tetrissh.h"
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

/** Reply buffer for a read that returns many rows (every distinct account's
 * best score, or the server-wide recent list). Sized generously rather than
 * paginated - see history.h's file comment on why an oversized reply reads
 * as "unavailable" instead of a wrong count. */
#define WIDE_BODY_MAX 16384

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

/* --- reading the table back ------------------------------------------------
 *
 * See history.h's file comment for why every statement below is a plain,
 * unbounded select rather than a pagination scheme, and why no read here
 * takes HISTORY_SEM_NAME or opens a transaction.
 */

/** One field, copied and parsed as a long long. Returns 0, or -1 if it does
 * not fit or is not an integer - the fields this is used on are integers
 * this file itself wrote. */
static int field_ll(const char *p, size_t len, long long *out)
{
    char text[32];
    if (len == 0 || len >= sizeof text)
        return -1;
    memcpy(text, p, len);
    text[len] = '\0';
    char *end;
    *out = strtoll(text, &end, 10);
    return *end == '\0' ? 0 : -1;
}

/** One field, copied into a fixed-size name buffer, truncated to fit rather
 * than rejected: a name this file did not write (through some future writer)
 * should not turn an otherwise-good row into a failed read. */
static void field_name(const char *p, size_t len, char *dst, size_t cap)
{
    if (len >= cap)
        len = cap - 1;
    memcpy(dst, p, len);
    dst[len] = '\0';
}

/** Runs sql, which must be an aggregate expected to return exactly one row
 * with one field (max(...) or count(...) over a WHERE that is already known
 * to match at least one row - see history_read_player(), the only caller).
 * Returns the value, or -1 if the reply is not that shape. -1 is safe as a
 * failure sentinel here: score, lines and count are never negative. */
static long long read_scalar(tdb_socket_t *conn, const char *sql)
{
    char body[BODY_MAX];
    if (tdb_socket_exec(conn, sql, body, sizeof body) != TDB_OK)
        return -1;
    if (tdb_row_count(body) != 1)
        return -1;

    const char *f[1];
    size_t len[1];
    if (tdb_row_fields(body, 0, f, len, 1) != 1)
        return -1;

    long long v;
    return field_ll(f[0], len[0], &v) == 0 ? v : -1;
}

void history_read_player(const char *user_name, PlayerHistory *out)
{
    memset(out, 0, sizeof *out);
    out->status = HISTORY_VIEW_UNAVAILABLE;

    char quoted[QUOTED_MAX];
    tdb_quote(quoted, sizeof quoted, user_name);

    tdb_socket_t *conn = conn_open();
    if (conn == NULL)
    {
        (void)log_send(LOG_DEBUG,
                       "history: player history query: database unreachable");
        return;
    }

    char sql[256];
    char body[BODY_MAX];
    snprintf(sql, sizeof sql,
             "select score, lines, ts_start, ts_end from " HISTORY_DB_TABLE
             " where user_name = %s order by id desc;",
             quoted);

    if (tdb_socket_exec(conn, sql, body, sizeof body) != TDB_OK)
    {
        tdb_socket_close(conn);
        (void)log_send(LOG_DEBUG, "history: player history query failed");
        return;
    }

    int rows = tdb_row_count(body);
    if (rows < 0)
    {
        tdb_socket_close(conn);
        (void)log_send(LOG_DEBUG,
                       "history: player history reply carried no table");
        return;
    }
    if (rows == 0)
    {
        tdb_socket_close(conn);
        out->status = HISTORY_VIEW_EMPTY;
        return;
    }

    int n = rows < HISTORY_VIEW_ROUNDS ? rows : HISTORY_VIEW_ROUNDS;
    for (int i = 0; i < n; i++)
    {
        const char *f[4];
        size_t len[4];
        long long score, lines, ts_start, ts_end;

        if (tdb_row_fields(body, i, f, len, 4) != 4 ||
            field_ll(f[0], len[0], &score) != 0 ||
            field_ll(f[1], len[1], &lines) != 0 ||
            field_ll(f[2], len[2], &ts_start) != 0 ||
            field_ll(f[3], len[3], &ts_end) != 0)
        {
            tdb_socket_close(conn);
            (void)log_send(LOG_DEBUG,
                           "history: a history row has an unreadable field");
            return;
        }
        out->recent[i].score = (int32_t)score;
        out->recent[i].lines = (int32_t)lines;
        out->recent[i].ts_start = (int32_t)ts_start;
        out->recent[i].ts_end = (int32_t)ts_end;
    }
    out->recent_count = n;

    /* rows > 0 was already established above, so these three aggregates are
     * each over a non-empty group and read_scalar()'s one-row assumption
     * holds. */
    snprintf(sql, sizeof sql,
             "select max(score) from " HISTORY_DB_TABLE
             " where user_name = %s;",
             quoted);
    long long best_score = read_scalar(conn, sql);

    snprintf(sql, sizeof sql,
             "select max(lines) from " HISTORY_DB_TABLE
             " where user_name = %s;",
             quoted);
    long long best_lines = read_scalar(conn, sql);

    snprintf(sql, sizeof sql,
             "select count(id) from " HISTORY_DB_TABLE
             " where user_name = %s;",
             quoted);
    long long games_played = read_scalar(conn, sql);

    tdb_socket_close(conn);

    if (best_score < 0 || best_lines < 0 || games_played < 0)
    {
        (void)log_send(LOG_DEBUG,
                       "history: a player history aggregate query failed");
        return; /* out->status stays HISTORY_VIEW_UNAVAILABLE */
    }

    out->best_score = (int32_t)best_score;
    out->best_lines = (int32_t)best_lines;
    out->games_played = (int32_t)games_played;
    out->status = HISTORY_VIEW_OK;
}

int history_read_recent(HistoryRow *out, int max)
{
    tdb_socket_t *conn = conn_open();
    if (conn == NULL)
    {
        (void)log_send(LOG_DEBUG,
                       "history: recent-rounds query: database unreachable");
        return -1;
    }

    char body[WIDE_BODY_MAX];
    tdb_status_t st = tdb_socket_exec(
        conn,
        "select user_name, score, lines, ts_start, ts_end from " HISTORY_DB_TABLE
        " order by id desc;",
        body, sizeof body);
    tdb_socket_close(conn);
    if (st != TDB_OK)
    {
        (void)log_send(LOG_DEBUG, "history: recent-rounds query failed");
        return -1;
    }

    int rows = tdb_row_count(body);
    if (rows < 0)
    {
        (void)log_send(LOG_DEBUG,
                       "history: recent-rounds reply carried no table");
        return -1;
    }

    int n = rows < max ? rows : max;
    for (int i = 0; i < n; i++)
    {
        const char *f[5];
        size_t len[5];
        long long score, lines, ts_start, ts_end;

        if (tdb_row_fields(body, i, f, len, 5) != 5 ||
            field_ll(f[1], len[1], &score) != 0 ||
            field_ll(f[2], len[2], &lines) != 0 ||
            field_ll(f[3], len[3], &ts_start) != 0 ||
            field_ll(f[4], len[4], &ts_end) != 0)
        {
            (void)log_send(LOG_DEBUG,
                           "history: a recent-rounds row has an unreadable "
                           "field");
            return -1;
        }
        field_name(f[0], len[0], out[i].user_name, sizeof out[i].user_name);
        out[i].score = (int)score;
        out[i].lines = (int)lines;
        out[i].ts_start = ts_start;
        out[i].ts_end = ts_end;
    }
    return n;
}

int history_read_best_scores(HistoryRow *out, int max)
{
    tdb_socket_t *conn = conn_open();
    if (conn == NULL)
    {
        (void)log_send(LOG_DEBUG,
                       "history: best-scores query: database unreachable");
        return -1;
    }

    char body[WIDE_BODY_MAX];
    tdb_status_t st =
        tdb_socket_exec(conn,
                        "select user_name, max(score) from " HISTORY_DB_TABLE
                        " group by user_name;",
                        body, sizeof body);
    tdb_socket_close(conn);
    if (st != TDB_OK)
    {
        (void)log_send(LOG_DEBUG, "history: best-scores query failed");
        return -1;
    }

    int rows = tdb_row_count(body);
    if (rows < 0)
    {
        (void)log_send(LOG_DEBUG, "history: best-scores reply carried no table");
        return -1;
    }

    int n = rows < max ? rows : max;
    for (int i = 0; i < n; i++)
    {
        const char *f[2];
        size_t len[2];
        long long score;

        if (tdb_row_fields(body, i, f, len, 2) != 2 ||
            field_ll(f[1], len[1], &score) != 0)
        {
            (void)log_send(
                LOG_DEBUG, "history: a best-scores row has an unreadable field");
            return -1;
        }
        field_name(f[0], len[0], out[i].user_name, sizeof out[i].user_name);
        out[i].score = (int)score;
        out[i].lines = 0;
        out[i].ts_start = 0;
        out[i].ts_end = 0;
    }
    return n;
}

/* --- HISTORY dispatch arm --------------------------------------------------
 *
 * push_history() and push_status() duplicate the small serialize-and-send
 * shape session.c's push_request()/session_push_reject() already have,
 * rather than sharing it: history.c is a separate translation unit within
 * the same session binary, with nothing exported for this to call, exactly
 * the position libtetrisauth/tauth.c's own reply() is in for the same
 * reason.
 */

/** Serializes ph as UPD_HISTORY /player/history and sends it. Called once by
 * history_offer(), with the result of a read (or the guest/unavailable
 * status, if none was attempted). Returns 0, or -1 on a serialize or send
 * failure. */
static int push_history(session_t *sh, const PlayerHistory *ph)
{
    htttp_request_t req;
    memset(&req, 0, sizeof req);
    snprintf(req.method, sizeof req.method, "UPD_HISTORY");
    snprintf(req.path, sizeof req.path, "/player/history");
    (void)htttp_header_set(req.headers, &req.n_headers, "Content-Type",
                           "application/tetris-state");
    req.body = (const uint8_t *)ph;
    req.body_len = (uint32_t)sizeof *ph;

    uint8_t out[SESSION_MAX_FRAME];
    uint32_t out_len = sizeof out;
    if (htttp_serialize_request(&req, out, &out_len) != HTTTP_OK)
        return -1;
    return session_send(sh, out, out_len) == SESSION_OK ? 0 : -1;
}

/** Sends a bare status response - used for the 409 refusal only. */
static int push_status(session_t *sh, int status)
{
    htttp_response_t res;
    memset(&res, 0, sizeof res);
    res.status = status;

    uint8_t out[SESSION_MAX_FRAME];
    uint32_t out_len = sizeof out;
    if (htttp_serialize_response(&res, out, &out_len) != HTTTP_OK)
        return -1;
    return session_send(sh, out, out_len) == SESSION_OK ? 0 : -1;
}

bool history_offer(const htttp_request_t *req, session_t *sh,
                   const char *user_name, SessionPhase phase)
{
    if (strcmp(req->method, "HISTORY") != 0)
        return false;

    if (phase == SESSION_PLAYING)
    {
        int rc = push_status(sh, 409);
        (void)log_send(LOG_WARN,
                       "operation=history_offer phase=complete status=409 "
                       "rc=%d",
                       rc);
        return true;
    }

    PlayerHistory ph;
    memset(&ph, 0, sizeof ph);

    if (user_name[0] == '\0')
        ph.status = HISTORY_VIEW_GUEST;
    else
        history_read_player(user_name, &ph);

    int rc = push_history(sh, &ph);
    (void)log_send(rc == 0 ? LOG_INFO : LOG_ERROR,
                   "operation=history_offer phase=complete view_status=%d "
                   "rc=%d",
                   ph.status, rc);
    return true;
}
