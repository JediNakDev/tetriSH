/* config.c - the complete log_ namespace owned by tetrislogd. */

#include "tetrislogd/tetrislogd.h"

#include "libcommon/rc.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/un.h>

#define DEFAULT_SOCKET_PATH "var/run/tetrislogd.sock"
#define DEFAULT_LOG_PATH "var/log/tetrisd.log"
#define DEFAULT_DB_DIR "var/db_log"

const char *const logd_rc_keys[] = {
    "log_path", "log_ipc", "log_level", "log_send_attempts", "log_db",
    "log_db_dir", "log_db_jar", "log_db_java", "log_db_queue", NULL,
};

typedef struct {
  logd_opts_t opts;
  char defect[128];
} logd_conf_t;

void logd_opts_default(logd_opts_t *opts) {
  snprintf(opts->socket_path, sizeof(opts->socket_path), "%s",
           DEFAULT_SOCKET_PATH);
  snprintf(opts->log_path, sizeof(opts->log_path), "%s", DEFAULT_LOG_PATH);
  opts->min_level = LOG_DEBUG;
  opts->echo = 0;
  opts->db_enable = 0;
  tdb_opts_default(&opts->db);
  snprintf(opts->db.dir, sizeof(opts->db.dir), "%s", DEFAULT_DB_DIR);
}

static int parse_int(const char *value, long lo, long hi, long *out) {
  char *end;
  errno = 0;
  long n = strtol(value, &end, 10);

  if (errno == ERANGE || end == value || *end != '\0' || n < lo || n > hi)
    return -1;
  *out = n;
  return 0;
}

static int parse_bool(const char *value, int *out) {
  static const char *const yes[] = {"on", "yes", "true", "1"};
  static const char *const no[] = {"off", "no", "false", "0"};

  for (size_t i = 0; i < sizeof(yes) / sizeof(yes[0]); i++) {
    if (strcasecmp(value, yes[i]) == 0) {
      *out = 1;
      return 0;
    }
    if (strcasecmp(value, no[i]) == 0) {
      *out = 0;
      return 0;
    }
  }
  return -1;
}

static int copy_value(char *dst, size_t cap, const char *value) {
  size_t len = strlen(value);

  if (len == 0 || len >= cap)
    return -1;
  memcpy(dst, value, len + 1);
  return 0;
}

static void note_bad(logd_conf_t *conf, const char *key, const char *value) {
  if (conf->defect[0] == '\0')
    snprintf(conf->defect, sizeof(conf->defect), "%s = %s", key, value);
}

static void apply(const char *key, const char *value, void *ctx) {
  logd_conf_t *conf = ctx;
  long number;

  if (strcmp(key, "log_path") == 0) {
    if (copy_value(conf->opts.log_path, sizeof(conf->opts.log_path), value) != 0)
      note_bad(conf, key, value);
  } else if (strcmp(key, "log_ipc") == 0) {
    if (copy_value(conf->opts.socket_path,
                   sizeof(((struct sockaddr_un *)0)->sun_path), value) != 0)
      note_bad(conf, key, value);
  } else if (strcmp(key, "log_level") == 0) {
    if (log_level_parse(value, &conf->opts.min_level) != 0)
      note_bad(conf, key, value);
  } else if (strcmp(key, "log_send_attempts") == 0) {
    if (parse_int(value, 1, 1000, &number) != 0)
      note_bad(conf, key, value);
  } else if (strcmp(key, "log_db") == 0) {
    if (parse_bool(value, &conf->opts.db_enable) != 0)
      note_bad(conf, key, value);
  } else if (strcmp(key, "log_db_dir") == 0) {
    if (copy_value(conf->opts.db.dir, sizeof(conf->opts.db.dir), value) != 0)
      note_bad(conf, key, value);
  } else if (strcmp(key, "log_db_jar") == 0) {
    if (copy_value(conf->opts.db.jar, sizeof(conf->opts.db.jar), value) != 0)
      note_bad(conf, key, value);
  } else if (strcmp(key, "log_db_java") == 0) {
    if (copy_value(conf->opts.db.java, sizeof(conf->opts.db.java), value) != 0)
      note_bad(conf, key, value);
  } else if (strcmp(key, "log_db_queue") == 0) {
    if (parse_int(value, 1, LONG_MAX, &number) != 0)
      note_bad(conf, key, value);
    else
      conf->opts.db.queue_cap = (size_t)number;
  } else if (strncmp(key, "log_", 4) == 0) {
    note_bad(conf, key, value);
  }
}

int logd_load_rc(const char *rc_path, logd_opts_t *opts) {
  if (rc_path == NULL || opts == NULL)
    return -1;

  logd_conf_t conf;
  memset(&conf, 0, sizeof(conf));
  conf.opts = *opts;

  int applied = rc_load(rc_path, apply, &conf);
  if (applied < 0) {
    fprintf(stderr, "tetrislogd: cannot read %s: %s\n", rc_path,
            strerror(errno));
    return -1;
  }
  if (conf.defect[0] != '\0') {
    fprintf(stderr, "tetrislogd: %s: invalid directive (%s)\n", rc_path,
            conf.defect);
    return -1;
  }

  *opts = conf.opts;
  return applied;
}
