/*
 * authconf.c - the five .tetrishrc values bin/session reads on the auth path.
 *
 * Phase 4e (#55), key set and behaviour from #60. Contract in tauth_priv.h,
 * tables in docs/libtetrisauth.md.
 *
 * The session reader validates only the five values it consumes. It does not
 * reject unknown keys because it cannot know the whole db_ namespace, and a
 * warning from a process already serving a client is noise nobody sees.
 * tauth_rc_validate() is the separate operator-facing adapter used by
 * bin/tetrisdb start: it owns the complete auth_ namespace and rejects an
 * unknown key while a human is watching (#60 decision 6).
 *
 * The one thing worth reading twice is the freeze rule, because it looks like
 * caching and is its opposite. A SUCCESS is frozen, so a running session never
 * sees its attempt cap change underneath it. A FAILURE is not remembered at
 * all, so an operator who creates the file repairs every live session on its
 * next LOGIN with no restart of anything - the same rule #58 gives the JWT
 * secret and #52 gives runner reachability, and for the same reason: a
 * remembered failure is a degradation that never recovers.
 */

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>

#include "libcommon/logmsg.h"
#include "libcommon/rc.h"
#include "libtetrisauth/config.h"

#include "tauth_priv.h"

/* Defaults, which are also what runs when the file cannot be read at all.
 *
 * The last two repeat tdb_socket_opts_default()'s, and nothing checks that the
 * two agree - stated plainly rather than left for a reader to discover,
 * because the copies live in different libraries and the disagreement would
 * be silent when an operator omits either key and accepts its default. The
 * complete sample names both explicitly, so an installed configuration does
 * not rely on these copies. */
#define CONF_DB_TIMEOUT_MS 2000
#define CONF_DB_IPC "var/run/tetrisdb.sock"

static auth_conf_t g_conf = {
    .max_attempts = TAUTH_DEFAULT_MAX_ATTEMPTS,
    .token_ttl = TAUTH_DEFAULT_TOKEN_TTL,
    .pbkdf2_iters = TAUTH_DEFAULT_PBKDF2_ITERS,
    .db_timeout_ms = CONF_DB_TIMEOUT_MS,
    .db_sock = CONF_DB_IPC,
};

/* Set by the first load that produced usable values, and never cleared. */
static int g_frozen;

const char *const tauth_rc_keys[] = {
    "auth_max_attempts", "auth_token_ttl", "auth_pbkdf2_iters", NULL,
};

/* What the directive callback is filling in, plus the first thing that went
 * wrong. The callback cannot return a status, so the ctx carries one.
 *
 * defect is the whole failure state: empty means every key of ours parsed. A
 * separate bad flag would be a second variable saying the same thing, and the
 * directive count is already rc_load()'s return value. */
typedef struct {
  auth_conf_t conf;
  char defect[128]; /* the first unusable value of ours, named */
} conf_load_t;

/* Whole-string strtol in [lo, hi]. A trailing character is a rejection, not a
 * prefix to parse: "2000ms" is a value an operator meant something by, and
 * silently reading 2000 out of it is the wrong kind of helpful. */
static int parse_int(const char *value, long lo, long hi, int *out) {
  char *end;
  long v = strtol(value, &end, 10);

  if (end == value || *end != '\0' || v < lo || v > hi)
    return -1;
  *out = (int)v;
  return 0;
}

/* The FIRST unusable value wins the report. A later one does not overwrite it,
 * because an operator fixing the file top to bottom wants the first thing that
 * is wrong, and every one of them is fatal to the load either way. */
static void note_bad(conf_load_t *st, const char *key, const char *value) {
  if (st->defect[0] == '\0')
    snprintf(st->defect, sizeof st->defect, "%s = %s", key, value);
}

/* Returns 1 for a recognised usable key, 0 for another namespace, and -1 for
 * a recognised key whose value is outside its settled range. */
static int parse_auth(const char *key, const char *value, auth_conf_t *conf) {
  if (strcmp(key, "auth_max_attempts") == 0)
    return parse_int(value, 1, 100, &conf->max_attempts) == 0 ? 1 : -1;
  if (strcmp(key, "auth_token_ttl") == 0)
    return parse_int(value, 60, 31536000, &conf->token_ttl) == 0 ? 1 : -1;
  if (strcmp(key, "auth_pbkdf2_iters") == 0) {
    /* No floor beyond 1, deliberately. Any floor low enough for the test
     * suite's four-process sweep to run in under a second stops nobody in
     * production (#60 decision 8). */
    return parse_int(value, 1, 10000000, &conf->pbkdf2_iters) == 0 ? 1 : -1;
  }
  return 0;
}

/*
 * One directive. Keys that are not ours are skipped in silence, which is most
 * of them - the shell's own lines, tetrislogd's whole namespace, and the db_
 * keys the launcher reads and this process does not.
 */
static void apply(const char *key, const char *value, void *ctx) {
  conf_load_t *st = ctx;

  int auth = parse_auth(key, value, &st->conf);
  if (auth != 0) {
    if (auth < 0)
      note_bad(st, key, value);
    return;
  }
  if (strcmp(key, "db_timeout") == 0) {
    if (parse_int(value, 100, 60000, &st->conf.db_timeout_ms) != 0)
      note_bad(st, key, value);
    return;
  }
  if (strcmp(key, "db_ipc") == 0) {
    struct sockaddr_un probe;

    if (value[0] == '\0' || strlen(value) >= sizeof probe.sun_path ||
        strlen(value) >= sizeof st->conf.db_sock) {
      note_bad(st, key, value);
      return;
    }
    snprintf(st->conf.db_sock, sizeof st->conf.db_sock, "%s", value);
    return;
  }
}

static void validate_auth(const char *key, const char *value, void *ctx) {
  conf_load_t *st = ctx;
  int parsed = parse_auth(key, value, &st->conf);

  if (parsed < 0 || (parsed == 0 && strncmp(key, "auth_", 5) == 0))
    note_bad(st, key, value);
}

int tauth_rc_validate(const char *rc_path) {
  if (rc_path == NULL)
    return -1;

  conf_load_t st;
  memset(&st, 0, sizeof(st));
  st.conf = g_conf;

  int applied = rc_load(rc_path, validate_auth, &st);
  if (applied < 0) {
    fprintf(stderr, "tetrisdb: cannot read %s\n", rc_path);
    return -1;
  }
  if (st.defect[0] != '\0') {
    fprintf(stderr, "tetrisdb: %s: invalid directive (%s)\n", rc_path,
            st.defect);
    return -1;
  }
  return applied;
}

const auth_conf_t *auth_conf(void) { return &g_conf; }

int auth_conf_load(void) {
  if (g_frozen)
    return 0;

  conf_load_t st;
  memset(&st, 0, sizeof st);
  st.conf = g_conf;

  int applied = rc_load(RC_PATH, apply, &st);
  if (applied < 0) {
    log_send(LOG_ERROR,
             "auth: %s could not be read; LOGIN and REGISTER will answer 500 "
             "and the attempt counter runs on %d. GUEST is unaffected",
             RC_PATH, g_conf.max_attempts);
    return -1;
  }
  if (st.defect[0] != '\0') {
    log_send(LOG_ERROR,
             "auth: %s: unusable value (%s); LOGIN and REGISTER answer 500 "
             "until it is corrected. GUEST is unaffected",
             RC_PATH, st.defect);
    return -1;
  }

  g_conf = st.conf;
  g_frozen = 1;

  /* The answer to "was the file actually found, and what is this box running
   * on" - one line, greppable, naming every resolved value rather than only
   * the ones that differ from a default (#60 decision 9). */
  log_send(LOG_INFO,
           "auth: %s (%d directives): max_attempts=%d token_ttl=%d "
           "pbkdf2_iters=%d db_ipc=%s db_timeout=%d",
           RC_PATH, applied, g_conf.max_attempts, g_conf.token_ttl,
           g_conf.pbkdf2_iters, g_conf.db_sock, g_conf.db_timeout_ms);
  return 0;
}
