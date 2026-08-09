#ifndef LIBCOMMON_LOGMSG_H
#define LIBCOMMON_LOGMSG_H

#include <stdarg.h>
#include <stddef.h>
#include <sys/types.h>

#define LOG_MSG_MAX 256

typedef enum {
  LOG_INFO = 0,
  LOG_WARN = 1,
  LOG_ERROR = 2,
  LOG_DEBUG = 3
} log_level_t;

typedef struct {
  pid_t pid; /* sender's getpid() */
  log_level_t level;
  unsigned long dropped; /* every drop this sender has counted but hasn't yet
                            handed to tetrislogd, piggy backing log */
  char msg[LOG_MSG_MAX];
} log_msg_t;

typedef struct {
  const char *operation;
  log_level_t level;
  long long status;
  int active;
} log_scope_t;

/* === Level helpers (no I/O, safe anywhere) === */

/* Severity rank for filtering: DEBUG < INFO < WARN < ERROR. An out-of-range
 * level ranks highest, so a corrupt record is never silently filtered out. */
int log_level_rank(log_level_t level);

/* Parse a level name, case-insensitive ("info", "WARN", "error", "debug"). */
int log_level_parse(const char *name, log_level_t *out);

/* === Sender side === */

int log_open(const char *socket_path);

int log_send(log_level_t level, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));

/* va_list form of log_send(), for callers with their own varargs wrapper. */
int log_vsend(log_level_t level, const char *fmt, va_list ap);

unsigned long get_log_dropped(void);

void log_close(void);

log_scope_t log_scope_start(log_level_t level, const char *operation);
void log_scope_finish(log_scope_t *scope);

#define LOG_SCOPE(level_)                                                      \
  log_scope_t log_scope_ __attribute__((cleanup(log_scope_finish))) =          \
      log_scope_start((level_), __func__)

#define LOG_SCOPE_OUTCOME(level_, status_)                                     \
  do {                                                                         \
    log_scope_.level = (level_);                                               \
    log_scope_.status = (status_);                                             \
  } while (0)

#define LOG_RETURN_SCALAR(value_)                                              \
  do {                                                                         \
    __auto_type log_result_ = (value_);                                        \
    log_scope_.status = (long long)log_result_;                                \
    return log_result_;                                                        \
  } while (0)

#define LOG_RETURN_POINTER(value_)                                             \
  do {                                                                         \
    __auto_type log_result_ = (value_);                                        \
    log_scope_.status = log_result_ == NULL ? -1 : 0;                          \
    return log_result_;                                                        \
  } while (0)

#define LOG_RETURN_VALUE(value_)                                               \
  do {                                                                         \
    __auto_type log_result_ = (value_);                                        \
    log_scope_.status = 0;                                                     \
    return log_result_;                                                        \
  } while (0)

#endif /* LIBCOMMON_LOGMSG_H */
