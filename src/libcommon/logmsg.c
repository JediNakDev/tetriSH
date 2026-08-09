#include "libcommon/logmsg.h"

#include "libcommon/rc.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

/* Process-wide sender state. -1 fd means "not open": every send is a drop. */
static int glb_fd = -1;
static int glb_suppress_scope;
static char glb_path[sizeof(((struct sockaddr_un *)0)->sun_path)];
static unsigned long glb_dropped;    /**< Lifetime drops */
static unsigned long glb_unreported; /**< Current unreported drops */
static int glb_max_attempts; /* overridable via log_send_attempts in rc */

int log_level_rank(log_level_t level) {
  switch (level) {
  case LOG_DEBUG:
    return 0;
  case LOG_INFO:
    return 1;
  case LOG_WARN:
    return 2;
  case LOG_ERROR:
    return 3;
  }
  return 4; /* unknown: ranks above ERROR so filtering never hides it */
}

int log_level_parse(const char *name, log_level_t *out) {
  static const struct {
    const char *name;
    log_level_t level;
  } names[] = {
      {"info", LOG_INFO},
      {"warn", LOG_WARN},
      {"error", LOG_ERROR},
      {"debug", LOG_DEBUG},
  };

  if (name == NULL || out == NULL)
    return -1;

  for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
    if (strcasecmp(name, names[i].name) == 0) {
      *out = names[i].level;
      return 0;
    }
  }
  return -1;
}

static int sender_connect_socket(void) {
  struct sockaddr_un addr;

  if (glb_path[0] == '\0') {
    errno = EINVAL;
    return -1;
  }

  int fd = socket(AF_UNIX, SOCK_DGRAM, 0);
  if (fd < 0)
    return -1;

  int flags = fcntl(fd, F_GETFL, 0);
  if (flags >= 0)
    /* O_NONBLOCK => a send() on this socket never blocks the caller */
    (void)fcntl(fd, F_SETFL, flags | O_NONBLOCK);
  /* FD_CLOEXEC => the fd is automatically closed if this process later
   * execs a child */
  (void)fcntl(fd, F_SETFD, FD_CLOEXEC);

  memset(&addr, 0, sizeof(addr));
  addr.sun_family = AF_UNIX;
  memcpy(addr.sun_path, glb_path, strlen(glb_path) + 1);

  if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
    int saved = errno;
    close(fd);
    errno = saved;
    return -1;
  }

  glb_fd = fd;
  return 0;
}

static void sender_disconnect_socket(void) {
  if (glb_fd >= 0) {
    close(glb_fd);
    glb_fd = -1;
  }
}

int log_open(const char *socket_path) {
  if (socket_path == NULL || socket_path[0] == '\0') {
    errno = EINVAL;
    return -1;
  }
  if (strlen(socket_path) >= sizeof(glb_path)) {
    errno = ENAMETOOLONG;
    return -1;
  }
  /* Tear down existing connection first. */
  log_close();
  memcpy(glb_path, socket_path, strlen(socket_path) + 1);
  glb_suppress_scope = 1;
  (void)rc_get_int("log_send_attempts", 2, 1, 1000, &glb_max_attempts);
  glb_suppress_scope = 0;
  return sender_connect_socket();
}

void log_close(void) {
  if (glb_fd >= 0 && glb_unreported > 0)
    (void)log_send(LOG_WARN, "sender exiting with %lu dropped records",
                   glb_unreported);
  sender_disconnect_socket();
}

unsigned long get_log_dropped(void) { return glb_dropped; }

static int drop_one(void) {
  glb_dropped++;
  if (glb_unreported < ULONG_MAX)
    glb_unreported++;
  return -1;
}

int log_vsend(log_level_t level, const char *fmt, va_list ap) {
  log_msg_t m;

  if (fmt == NULL)
    return drop_one();

  memset(&m, 0, sizeof(m));
  m.pid = getpid();
  m.level = level;
  /* Piggyback the outstanding drop report. */
  m.dropped = glb_unreported;
  /* vsnprintf always NUL-terminates and truncates */
  (void)vsnprintf(m.msg, sizeof(m.msg), fmt, ap);

  if (glb_fd < 0 && sender_connect_socket() < 0)
    return drop_one();

  for (int attempt = 0; attempt < glb_max_attempts; attempt++) {
    if (send(glb_fd, &m, sizeof(m), 0) == (ssize_t)sizeof(m)) {
      glb_unreported -= m.dropped;
      return 0;
    }

    /* This whitelist is "the peer/socket went away" errors */
    if (errno != ECONNRESET && errno != ECONNREFUSED && errno != ENOENT &&
        errno != ENOTCONN && errno != EPIPE)
      break;

    sender_disconnect_socket();
    if (sender_connect_socket() < 0)
      break;
  }

  return drop_one();
}

int log_send(log_level_t level, const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  int rc = log_vsend(level, fmt, ap);
  va_end(ap);
  return rc;
}

log_scope_t log_scope_start(log_level_t level, const char *operation) {
  log_scope_t scope = {
      .operation = operation,
      .level = level,
      .status = 0,
      .active = glb_path[0] != '\0' && !glb_suppress_scope,
  };
  if (scope.active)
    (void)log_send(level, "operation=%s phase=start", operation);
  return scope;
}

void log_scope_finish(log_scope_t *scope) {
  if (!scope->active)
    return;
  (void)log_send(scope->level, "operation=%s phase=complete status=%lld",
                 scope->operation, scope->status);
}
