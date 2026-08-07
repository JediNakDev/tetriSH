#ifndef TETRISD_LOGPATH_H
#define TETRISD_LOGPATH_H

/**
 * @file logpath.h
 * @brief Opening the tetrislogd sender the way the rest of the server does.
 *
 * log_open() (libcommon/logmsg.h) takes a socket path and does not go looking
 * for one - deliberately, because libcommon owns no notion of a project root
 * (ADR 0003). Every server-side binary therefore has to answer the same
 * question before it can log: where is the socket tetrislogd bound?
 *
 * Answering it three times in three mains is how two of them end up disagreeing,
 * so it is answered once, here, exactly as tetrisctl/control_plane.h answers it
 * for ctl_ipc. Include this and call log_open_configured() - one call, at the
 * top of main, and the process is a sender.
 *
 * Used by tetrisd and tetrisctl. bin/session wants it too: it is exec'd, so it
 * inherits no sender and its libtetrisauth records go nowhere until it makes
 * this call for itself.
 */

#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "libcommon/logmsg.h"
#include "libcommon/rc.h"

#define LOG_SOCK_DEFAULT "var/run/tetrislogd.sock"

static inline void log_rc_directive(const char *key, const char *value,
                                    void *ctx) {
  char *dst = (char *)ctx;
  if (strcmp(key, "log_ipc") == 0)
    snprintf(dst, PATH_MAX, "%s", value);
}

static inline void log_socket_path(char *out, size_t out_len) {
  const char *root = getenv("TETRISD_ROOT");
  if (root == NULL || root[0] == '\0')
    root = ".";

  char rc_file[PATH_MAX];
  snprintf(rc_file, sizeof rc_file, "%s/%s", root, RC_PATH);

  char configured[PATH_MAX];
  snprintf(configured, sizeof configured, "%s", LOG_SOCK_DEFAULT);
  /* A missing rc file is not an error to rc_load, and must not be one here
   * either: the default is a working answer. */
  if (rc_load(rc_file, log_rc_directive, configured) < 0 ||
      configured[0] == '\0')
    snprintf(configured, sizeof configured, "%s", LOG_SOCK_DEFAULT);

  if (configured[0] == '/')
    snprintf(out, out_len, "%s", configured);
  else
    snprintf(out, out_len, "%s/%s", root, configured);
}

static inline int log_open_configured(void) {
  char sock[PATH_MAX];
  log_socket_path(sock, sizeof sock);
  return log_open(sock);
}

#endif /* TETRISD_LOGPATH_H */
