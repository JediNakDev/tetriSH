/**
 * @file config.c
 * @brief The complete log_ namespace owned by tetrislogd.
 */

#include "tetrislogd/tetrislogd.h"

#include "libcommon/rc.h"

#include <limits.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DEFAULT_SOCKET_PATH "var/run/tetrislogd.sock"
#define DEFAULT_LOG_PATH "var/log/tetrisd.log"
#define DEFAULT_DB_DIR "var/db_log"

#define DEFAULT_SUMMARY_SECS 30

#define MAX_SUMMARY_SECS 3600

/** Names the directive that stopped startup. Called by logd_load_rc() at the
 * first bad value, which is the one an operator fixing the file top to bottom
 * wants to hear about. */
static int refuse(const char *key) {
  fprintf(stderr, "tetrislogd: %s: invalid directive '%s'\n", RC_PATH, key);
  return -1;
}

void logd_opts_default(logd_opts_t *opts) {
  snprintf(opts->socket_path, sizeof(opts->socket_path), "%s",
           DEFAULT_SOCKET_PATH);
  snprintf(opts->log_path, sizeof(opts->log_path), "%s", DEFAULT_LOG_PATH);
  opts->min_level = LOG_DEBUG;
  opts->echo = 0;
  opts->summary_secs = DEFAULT_SUMMARY_SECS;
  opts->db_enable = 0;
  tdb_opts_default(&opts->db);
  snprintf(opts->db.dir, sizeof(opts->db.dir), "%s", DEFAULT_DB_DIR);
}

int logd_load_rc(logd_opts_t *opts) {
  if (opts == NULL)
    return -1;

  /* Seeded from the caller, so an absent key keeps whatever it set and only a
   * value the file actually got wrong stops us. Written back at the end, so a
   * refusal leaves *opts untouched. */
  logd_opts_t o = *opts;

  if (rc_get("log_path", NULL, o.log_path, sizeof o.log_path) != RC_VALUE_FOUND)
    return refuse("log_path");
  if (rc_get("log_ipc", NULL, o.socket_path, sizeof o.socket_path) !=
      RC_VALUE_FOUND)
    return refuse("log_ipc");
  if (rc_get("log_db_dir", NULL, o.db.dir, sizeof o.db.dir) != RC_VALUE_FOUND)
    return refuse("log_db_dir");
  if (rc_get("log_db_jar", NULL, o.db.jar, sizeof o.db.jar) != RC_VALUE_FOUND)
    return refuse("log_db_jar");
  if (rc_get("log_db_java", NULL, o.db.java, sizeof o.db.java) !=
      RC_VALUE_FOUND)
    return refuse("log_db_java");

  if (rc_get_int("log_summary_secs", 0, MAX_SUMMARY_SECS, &o.summary_secs) !=
      RC_VALUE_FOUND)
    return refuse("log_summary_secs");
  if (rc_get_bool("log_db", &o.db_enable) != RC_VALUE_FOUND)
    return refuse("log_db");

  /* Validated with a NULL destination: libcommon's sender is what consumes
   * log_send_attempts, but tetrislogd owns the log_ namespace, and an operator
   * who mistypes it should hear so from the daemon that owns the spelling. */
  if (rc_get_int("log_send_attempts", 1, 1000, NULL) != RC_VALUE_FOUND)
    return refuse("log_send_attempts");

  int queue_cap = (int)o.db.queue_cap;
  if (rc_get_int("log_db_queue", 1, INT_MAX, &queue_cap) != RC_VALUE_FOUND)
    return refuse("log_db_queue");
  o.db.queue_cap = (size_t)queue_cap;

  /* log_level's spelling belongs to the logger, so it is parsed here rather
   * than turned into a shape libcommon would have to know about. */
  char level[16];
  int found = rc_get("log_level", NULL, level, sizeof level);
  if (found != RC_VALUE_FOUND ||
      (found == 1 && log_level_parse(level, &o.min_level) < 0))
    return refuse("log_level");

  *opts = o;
  return 0;
}
