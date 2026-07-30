/*
 * config.c - rc-file overlay for tetrislogd's paths and level.
 *
 * Directive parsing itself lives in libcommon/rc.c, shared with every other
 * tetriSH component that reads .tetrishrc; this file only knows what
 * "log_ipc", "log_path" and "log_level" mean.
 */

#include "tetrislogd/tetrislogd.h"

#include "libcommon/rc.h"

#include <stdio.h>
#include <string.h>

/* Apply one recognised directive to opts (passed as ctx). Unknown keys are
 * ignored without comment: this file is shared with tetrish's .tetrishrc,
 * which carries directives (PATH=, commands) that mean nothing to us. */
static void apply(const char *key, const char *value, void *ctx)
{
    logd_opts_t *opts = ctx;

    if (strcmp(key, "log_ipc") == 0) {
        snprintf(opts->socket_path, sizeof(opts->socket_path), "%s", value);
    } else if (strcmp(key, "log_path") == 0) {
        snprintf(opts->log_path, sizeof(opts->log_path), "%s", value);
    } else if (strcmp(key, "log_level") == 0) {
        log_level_t lvl;
        if (log_level_parse(value, &lvl) == 0)
            opts->min_level = lvl;
        else
            fprintf(stderr,
                    "tetrislogd: rc: invalid log_level '%s', keeping default\n",
                    value);
    }
}

void logd_load_rc(const char *rc_path, logd_opts_t *opts)
{
    rc_load(rc_path, apply, opts);
}
