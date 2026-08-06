/*
 * authconf.c - the five .tetrishrc values bin/session reads on the auth path.
 *
 * Phase 4e (#55), key set and behaviour from #60. Contract in tauth_priv.h,
 * tables in docs/libtetrisauth.md.
 *
 * THIS FILE VALIDATES NOTHING ON BEHALF OF THE OPERATOR. bin/session is a
 * reader, not a validator: it does not know the whole db_ namespace, so it
 * cannot tell "misspelled mine" from "correctly spelled somebody else's", and
 * a warning from a process that is already serving a client is noise nobody
 * sees. bin/tetrisdb start owns both namespaces and refuses to start on an
 * unknown key, moments earlier, out of the same file, with a human watching
 * (#60 decision 6). What is here is range checking on the five keys this
 * library actually consumes, at the moment each value is seen.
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
#include "libcommon/root.h"

#include "tauth_priv.h"

/* Defaults, which are also what runs when the file cannot be read at all.
 *
 * The last two repeat tdb_socket_opts_default()'s, and nothing checks that the
 * two agree - stated plainly rather than left for a reader to discover,
 * because the copies live in different libraries and the disagreement would be
 * silent. They are only reached when .tetrishrc omits the key, and #60 makes
 * `tetrisdb start` refuse a file that does, so the window where they matter is
 * a session started against a config the launcher has not seen. */
#define CONF_MAX_ATTEMPTS 5
#define CONF_TOKEN_TTL 604800 /* 7 days */
#define CONF_PBKDF2_ITERS 600000
#define CONF_DB_TIMEOUT_MS 2000
#define CONF_DB_IPC "var/run/tetrisdb.sock"

static auth_conf_t g_conf = {
    .max_attempts = CONF_MAX_ATTEMPTS,
    .token_ttl = CONF_TOKEN_TTL,
    .pbkdf2_iters = CONF_PBKDF2_ITERS,
    .db_timeout_ms = CONF_DB_TIMEOUT_MS,
    .db_sock = CONF_DB_IPC, /* relative until a load resolves it */
};

/* Set by the first load that produced usable values, and never cleared. */
static int g_frozen;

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

/*
 * One directive. Keys that are not ours are skipped in silence, which is most
 * of them - the shell's own lines, tetrislogd's whole namespace, and the db_
 * keys the launcher reads and this process does not.
 */
static void apply(const char *key, const char *value, void *ctx) {
  conf_load_t *st = ctx;

  if (strcmp(key, "auth_max_attempts") == 0) {
    if (parse_int(value, 1, 100, &st->conf.max_attempts) != 0)
      note_bad(st, key, value);
    return;
  }
  if (strcmp(key, "auth_token_ttl") == 0) {
    if (parse_int(value, 60, 31536000, &st->conf.token_ttl) != 0)
      note_bad(st, key, value);
    return;
  }
  if (strcmp(key, "auth_pbkdf2_iters") == 0) {
    /* No floor beyond 1, deliberately. Any floor low enough for the test
     * suite's four-process sweep to run in under a second stops nobody in
     * production, so the mitigation is the LOG_INFO line below naming what
     * this box is actually hashing at, not a number that looks like a guard
     * (#60 decision 8). */
    if (parse_int(value, 1, 10000000, &st->conf.pbkdf2_iters) != 0)
      note_bad(st, key, value);
    return;
  }
  if (strcmp(key, "db_timeout") == 0) {
    if (parse_int(value, 100, 60000, &st->conf.db_timeout_ms) != 0)
      note_bad(st, key, value);
    return;
  }
  if (strcmp(key, "db_ipc") == 0) {
    /* Joined against the root first, then measured against sun_path, because
     * the length that matters is the one connect() will see and a relative
     * value is shorter than what it becomes. */
    char joined[PATH_MAX];
    struct sockaddr_un probe;

    if (tetrish_path(joined, sizeof joined, value) != 0 ||
        strlen(joined) >= sizeof probe.sun_path) {
      note_bad(st, key, value);
      return;
    }
    snprintf(st->conf.db_sock, sizeof st->conf.db_sock, "%s", joined);
    return;
  }
}

const auth_conf_t *auth_conf(void) { return &g_conf; }

int auth_conf_load(void) {
  if (g_frozen)
    return 0;

  conf_load_t st;
  memset(&st, 0, sizeof st);
  st.conf = g_conf;

  /* The default is relative, so it needs the same join the rc value gets. Done
   * before the read so that a file with no db_ipc line still ends up with an
   * absolute path, and so that an unresolvable root fails here rather than at
   * connect() time with a confusing message. */
  char joined[PATH_MAX];
  if (tetrish_path(joined, sizeof joined, CONF_DB_IPC) != 0) {
    log_send(LOG_ERROR,
             "auth: cannot resolve the project root; LOGIN and REGISTER will "
             "answer 500 until $TETRISD_ROOT or the working directory names a "
             "tetriSH checkout. GUEST is unaffected");
    return -1;
  }
  snprintf(st.conf.db_sock, sizeof st.conf.db_sock, "%s", joined);

  int applied = rc_load_root(apply, &st);
  if (applied < 0) {
    log_send(LOG_ERROR,
             "auth: %s/" RC_PATH " could not be read; LOGIN and REGISTER will "
             "answer 500 and the attempt counter runs on %d. GUEST is "
             "unaffected",
             tetrish_root(), g_conf.max_attempts);
    return -1;
  }
  if (st.defect[0] != '\0') {
    log_send(LOG_ERROR,
             "auth: %s/" RC_PATH ": unusable value (%s); LOGIN and REGISTER "
             "answer 500 until it is corrected. GUEST is unaffected",
             tetrish_root(), st.defect);
    return -1;
  }

  g_conf = st.conf;
  g_frozen = 1;

  /* The answer to "was the file actually found, and what is this box running
   * on" - one line, greppable, naming every resolved value rather than only
   * the ones that differ from a default (#60 decision 9). */
  log_send(LOG_INFO,
           "auth: %s/" RC_PATH " (%d directives): max_attempts=%d "
           "token_ttl=%d pbkdf2_iters=%d db_ipc=%s db_timeout=%d",
           tetrish_root(), applied, g_conf.max_attempts, g_conf.token_ttl,
           g_conf.pbkdf2_iters, g_conf.db_sock, g_conf.db_timeout_ms);
  return 0;
}
