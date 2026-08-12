#include "auth.h"
#include "libtetrisauth/auth.h"
#include "libtetrisdb/schema.h"
#include "libtetrisdb/socket/db.h"
#include "libtetrisutil/limits.h"
#include "libtetrisutil/logmsg.h"
#include <errno.h>
#include <fcntl.h>
#include <openssl/crypto.h>
#include <semaphore.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/** buffer size for body read from db */
#define BODY_MAX 4096

#define REG_SEM_NAME "/tetrish_register"
#define REG_WAIT_MS 5000

/* One poll of the semaphore, jittered so a herd released together does not
 * re-collide on a fixed period. */
#define REG_POLL_MIN_US 1000
#define REG_POLL_SPAN_US 4000

#define TXN_ATTEMPTS 3
#define TXN_BACKOFF_US 5000

#define SALT_HEX_LEN 32
#define DIGEST_HEX_LEN 64

/** A quoted username: two quotes, a NUL, and room for the doubling
 *db_quote() applies to any inner quote. */
#define QUOTED_MAX (MAX_USER_NAME * 2 + 4)

static unsigned poll_delay_us(void)
{
    return REG_POLL_MIN_US + (unsigned)getpid() % REG_POLL_SPAN_US;
}

static db_socket_t *conn_open(void)
{
    db_socket_opts_t opts;
    const auth_conf_t *conf = auth_conf();

    db_socket_opts_load(&opts);
    snprintf(opts.sock, sizeof opts.sock, "%s", conf->db_sock);
    opts.timeout_ms = conf->db_timeout_ms;

    return db_socket_open(&opts);
}

static sem_t *reg_acquire(void)
{
    sem_t *sem = sem_open(REG_SEM_NAME, O_CREAT, 0600, 1);
    if (sem == SEM_FAILED)
    {
        log_send(LOG_DEBUG, "auth: sem_open(" REG_SEM_NAME ") failed: %s",
                 strerror(errno));
        return NULL;
    }

    for (int waited_us = 0; waited_us < REG_WAIT_MS * 1000;)
    {
        if (sem_trywait(sem) == 0)
            return sem;

        unsigned nap = poll_delay_us();
        usleep(nap);
        waited_us += (int)nap;
    }

    log_send(LOG_DEBUG,
             "auth: no turn at " REG_SEM_NAME " within %d ms; registration "
             "answered 500",
             REG_WAIT_MS);
    sem_close(sem);
    return NULL;
}

static void reg_release(sem_t *sem)
{
    if (sem == NULL)
        return;
    sem_post(sem);
    sem_close(sem);
}

static int copy_text(const char *src, size_t len, char *dst, size_t cap)
{
    if (len == 0 || len >= cap)
        return -1;
    memcpy(dst, src, len);
    dst[len] = '\0';
    return 0;
}

acct_status_t account_login(const char *name, const cred_t *c, long long *id)
{
    log_send(LOG_DEBUG, "account login lookup user=%s", name);
    char quoted[QUOTED_MAX];
    char sql[256];
    char body[BODY_MAX];

    db_quote(quoted, sizeof quoted, name);

    snprintf(sql, sizeof sql,
             "select id, salt, digest, iters from " TETRISAUTH_DB_TABLE
             " where name = %s;",
             quoted);

    db_socket_t *conn = conn_open();
    if (conn == NULL)
    {
        (void)log_send(LOG_INFO,
                       "operation=account_login phase=complete status=%d",
                       ACCT_UNAVAILABLE);
        return ACCT_UNAVAILABLE;
    }

    db_status_t st = db_socket_exec(conn, sql, body, sizeof body);
    if (st == DB_RETRY)
        st = db_socket_exec(conn, sql, body, sizeof body);

    db_socket_close(conn);

    if (st != DB_OK)
    {
        log_send(LOG_DEBUG, "auth: login query failed (tdb status %d)",
                 (int)st);
        (void)log_send(LOG_INFO,
                       "operation=account_login phase=complete status=%d",
                       ACCT_UNAVAILABLE);
        return ACCT_UNAVAILABLE;
    }

    int rows = db_row_count(body);
    if (rows < 0)
    {
        log_send(LOG_DEBUG, "auth: the login reply carried no table");
        (void)log_send(LOG_INFO,
                       "operation=account_login phase=complete status=%d",
                       ACCT_UNAVAILABLE);
        return ACCT_UNAVAILABLE;
    }
    if (rows == 0)
    {
        (void)log_send(LOG_INFO,
                       "operation=account_login phase=complete status=%d",
                       ACCT_NO_USER);
        return ACCT_NO_USER;
    }

    const char *f[4];
    size_t len[4];
    int fields = db_row_fields(body, 0, f, len, 4);
    if (fields != 4)
    {
        log_send(LOG_DEBUG, "auth: a user row has %d fields, expected 4",
                 fields);
        (void)log_send(LOG_INFO,
                       "operation=account_login phase=complete status=%d",
                       ACCT_UNAVAILABLE);
        return ACCT_UNAVAILABLE;
    }
    if (len[1] != SALT_HEX_LEN || len[2] != DIGEST_HEX_LEN)
    {
        log_send(LOG_DEBUG, "auth: a user row has a malformed salt or digest");
        (void)log_send(LOG_INFO,
                       "operation=account_login phase=complete status=%d",
                       ACCT_UNAVAILABLE);
        return ACCT_UNAVAILABLE;
    }

    char text[32];
    if (copy_text(f[0], len[0], text, sizeof text) != 0)
    {
        log_send(LOG_DEBUG, "auth: a user row has an unreadable id");
        (void)log_send(LOG_INFO,
                       "operation=account_login phase=complete status=%d",
                       ACCT_UNAVAILABLE);
        return ACCT_UNAVAILABLE;
    }
    long long uid = strtoll(text, NULL, 10);

    if (copy_text(f[3], len[3], text, sizeof text) != 0)
    {
        log_send(LOG_DEBUG,
                 "auth: a user row has an unreadable iteration count");
        (void)log_send(LOG_INFO,
                       "operation=account_login phase=complete status=%d",
                       ACCT_UNAVAILABLE);
        return ACCT_UNAVAILABLE;
    }

    int iters = (int)strtol(text, NULL, 10);
    if (iters < 1)
    {
        log_send(LOG_DEBUG, "auth: a user row has an unusable iteration count");
        (void)log_send(LOG_INFO,
                       "operation=account_login phase=complete status=%d",
                       ACCT_UNAVAILABLE);
        return ACCT_UNAVAILABLE;
    }

    char want[DIGEST_HEX_LEN + 1];
    if (cred_hash(c, f[1], len[1], iters, want, sizeof want) != 0)
    {
        log_send(LOG_DEBUG, "auth: PBKDF2 failed on the login path");
        (void)log_send(LOG_INFO,
                       "operation=account_login phase=complete status=%d",
                       ACCT_UNAVAILABLE);
        return ACCT_UNAVAILABLE;
    }

    int match = CRYPTO_memcmp(want, f[2], DIGEST_HEX_LEN) == 0;
    OPENSSL_cleanse(want, sizeof want);

    if (!match)
    {
        (void)log_send(LOG_INFO,
                       "operation=account_login phase=complete status=%d",
                       ACCT_BAD_PASSWORD);
        return ACCT_BAD_PASSWORD;
    }

    *id = uid;
    (void)log_send(LOG_INFO, "operation=account_login phase=complete status=%d",
                   ACCT_OK);
    return ACCT_OK;
}

static db_status_t register_txn(db_socket_t *conn, const char *quoted,
                                const char *salt_hex, const char *digest_hex,
                                int iters, int *taken, long long *id)
{
    log_send(LOG_DEBUG, "account registration transaction iterations=%d",
             iters);
    char sql[512];
    char body[BODY_MAX];
    db_status_t st;

    *taken = 0;

    st = db_socket_exec(conn, "set transaction read write;", NULL, 0);
    if (st != DB_OK)
    {
        (void)log_send(LOG_INFO,
                       "operation=register_txn phase=complete status=%d", st);
        return st;
    }

    st = db_socket_exec(conn, "select max(id) from " TETRISAUTH_DB_TABLE ";",
                        body, sizeof body);
    log_send(LOG_DEBUG, "registration transaction allocated-id query status=%d",
             st);
    if (st != DB_OK)
    {
        (void)log_send(LOG_INFO,
                       "operation=register_txn phase=complete status=%d", st);
        return st;
    }

    long long next = db_next_id(body);
    if (next < 0)
    {
        log_send(LOG_DEBUG,
                 "auth: could not read max(id) from the registration "
                 "reply");
        (void)log_send(LOG_INFO,
                       "operation=register_txn phase=complete status=%d",
                       DB_ERROR);
        return DB_ERROR;
    }

    snprintf(sql, sizeof sql,
             "select id from " TETRISAUTH_DB_TABLE " where name = %s;", quoted);
    st = db_socket_exec(conn, sql, body, sizeof body);
    if (st != DB_OK)
    {
        (void)log_send(LOG_INFO,
                       "operation=register_txn phase=complete status=%d", st);
        return st;
    }

    int rows = db_row_count(body);
    if (rows < 0)
    {
        log_send(LOG_DEBUG, "auth: the existence check carried no table");
        (void)log_send(LOG_INFO,
                       "operation=register_txn phase=complete status=%d",
                       DB_ERROR);
        return DB_ERROR;
    }
    if (rows > 0)
    {
        (void)db_socket_exec(conn, "rollback;", NULL, 0);
        *taken = 1;
        (void)log_send(
            LOG_INFO, "operation=register_txn phase=complete status=%d", DB_OK);
        return DB_OK;
    }

    snprintf(sql, sizeof sql,
             "insert into " TETRISAUTH_DB_TABLE
             " values (%lld, %s, '%s', '%s', %d, %lld);",
             next, quoted, salt_hex, digest_hex, iters, (long long)time(NULL));
    st = db_socket_exec(conn, sql, NULL, 0);
    if (st != DB_OK)
    {
        (void)log_send(LOG_INFO,
                       "operation=register_txn phase=complete status=%d", st);
        return st;
    }

    st = db_socket_exec(conn, "commit;", NULL, 0);
    if (st != DB_OK)
    {
        (void)log_send(LOG_INFO,
                       "operation=register_txn phase=complete status=%d", st);
        return st;
    }

    *id = next;
    (void)log_send(LOG_INFO, "operation=register_txn phase=complete status=%d",
                   DB_OK);
    return DB_OK;
}

acct_status_t account_register(const char *name, const cred_t *c, long long *id)
{
    log_send(LOG_DEBUG, "account registration requested user=%s", name);
    const auth_conf_t *conf = auth_conf();
    char quoted[QUOTED_MAX];
    char salt_hex[SALT_HEX_LEN + 1];
    char digest_hex[DIGEST_HEX_LEN + 1];
    acct_status_t result = ACCT_UNAVAILABLE;

    db_quote(quoted, sizeof quoted, name);

    if (cred_new_salt(salt_hex, sizeof salt_hex) != 0)
    {
        log_send(LOG_DEBUG, "auth: RAND_bytes failed while making a salt");
        (void)log_send(LOG_INFO,
                       "operation=account_register phase=complete status=%d",
                       ACCT_UNAVAILABLE);
        return ACCT_UNAVAILABLE;
    }

    if (cred_hash(c, salt_hex, strlen(salt_hex), conf->pbkdf2_iters, digest_hex,
                  sizeof digest_hex) != 0)
    {
        log_send(LOG_DEBUG, "auth: PBKDF2 failed on the registration path");
        (void)log_send(LOG_INFO,
                       "operation=account_register phase=complete status=%d",
                       ACCT_UNAVAILABLE);
        return ACCT_UNAVAILABLE;
    }

    sem_t *sem = reg_acquire();
    if (sem == NULL)
    {
        (void)log_send(LOG_INFO,
                       "operation=account_register phase=complete status=%d",
                       ACCT_UNAVAILABLE);
        return ACCT_UNAVAILABLE;
    }

    db_socket_t *conn = conn_open();
    if (conn == NULL)
    {
        reg_release(sem);
        (void)log_send(LOG_INFO,
                       "operation=account_register phase=complete status=%d",
                       ACCT_UNAVAILABLE);
        return ACCT_UNAVAILABLE;
    }

    for (int attempt = 0; attempt < TXN_ATTEMPTS; attempt++)
    {
        int taken = 0;
        db_status_t st = register_txn(conn, quoted, salt_hex, digest_hex,
                                      conf->pbkdf2_iters, &taken, id);

        if (st == DB_RETRY)
        {
            usleep(TXN_BACKOFF_US);
            continue;
        }
        if (st != DB_OK)
        {
            log_send(LOG_DEBUG, "auth: registration failed (tdb status %d)",
                     (int)st);
            break;
        }
        result = taken ? ACCT_TAKEN : ACCT_OK;
        break;
    }

    db_socket_close(conn);
    reg_release(sem);
    (void)log_send(LOG_INFO,
                   "operation=account_register phase=complete status=%d",
                   result);
    return result;
}
