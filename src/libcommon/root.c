/**
 * @file root.c
 * @brief Resolving the project root. Contract in libcommon/root.h.
 *
 * The marker is sample.tetrishrc rather than .tetrishrc, deliberately:
 * .tetrishrc is the file an operator edits and may be absent from a fresh
 * checkout, while sample.tetrishrc is committed and is what makes a directory
 * recognisably this project.
 */

#include "libcommon/root.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

#define ROOT_MARKER "sample.tetrishrc"

static char g_root[PATH_MAX];
static int  g_resolved; /**< 0 unresolved, 1 resolved, -1 tried and failed. */

/** Does dir contain the marker that identifies a tetriSH checkout. */
static int has_marker(const char *dir)
{
    char        path[PATH_MAX];
    struct stat st;

    if (snprintf(path, sizeof path, "%s/" ROOT_MARKER, dir) >= (int)sizeof path)
        return 0;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

/**
 * Makes cand absolute and accepts it if it holds the marker.
 * Called by resolve() once per candidate. Returns 1 on acceptance.
 */
static int accept_candidate(const char *cand)
{
    char abs[PATH_MAX];

    if (cand == NULL || cand[0] == '\0')
        return 0;
    if (realpath(cand, abs) == NULL)
        return 0;
    if (!has_marker(abs))
        return 0;

    snprintf(g_root, sizeof g_root, "%s", abs);
    return 1;
}

/**
 * This executable's directory, or NULL.
 *
 * ADR 0003 finding 1: the previous attempt read /proc/self/exe, which does not
 * exist on macOS, so on the only platforms this project builds on that step
 * had never once run.
 */
static const char *exe_dir(char *buf, size_t cap)
{
#ifdef __APPLE__
    char     raw[PATH_MAX];
    uint32_t n = sizeof raw;

    if (_NSGetExecutablePath(raw, &n) != 0)
        return NULL;
#else
    char    raw[PATH_MAX];
    ssize_t n = readlink("/proc/self/exe", raw, sizeof raw - 1);

    if (n < 0)
        return NULL;
    raw[n] = '\0';
#endif

    char *slash = strrchr(raw, '/');
    if (slash == NULL)
        return NULL;
    *slash = '\0';
    if (snprintf(buf, cap, "%s", raw) >= (int)cap)
        return NULL;
    return buf;
}

/** Walks the candidates in ADR 0003's order. Called once, by tetrish_root(). */
static void resolve(void)
{
    const char *env = getenv("TETRISD_ROOT");
    char        dir[PATH_MAX];
    char        parent[PATH_MAX];

    g_resolved = -1;

    /* An explicit variable that fails the check is a hard error, not a
     * fall-through: a human set it deliberately, and guessing past it is how
     * the previous resolver cached a wrong answer into the environment. */
    if (env != NULL && env[0] != '\0') {
        if (accept_candidate(env)) {
            g_resolved = 1;
        } else {
            fprintf(stderr,
                    "tetrish: TETRISD_ROOT=%s does not contain " ROOT_MARKER
                    "\n",
                    env);
        }
        return;
    }

    if (exe_dir(dir, sizeof dir) != NULL) {
        if (accept_candidate(dir)) {
            g_resolved = 1;
            return;
        }
        /* bin/tetrisd sits one level down; ./tetrish sits at the root. */
        if (snprintf(parent, sizeof parent, "%s/..", dir) < (int)sizeof parent &&
            accept_candidate(parent)) {
            g_resolved = 1;
            return;
        }
    }

    if (accept_candidate(".")) {
        g_resolved = 1;
        return;
    }

    fprintf(stderr,
            "tetrish: cannot find the project root (no " ROOT_MARKER
            " in $TETRISD_ROOT, this program's directory, or %s)\n",
            getcwd(dir, sizeof dir) != NULL ? dir : "the working directory");
}

const char *tetrish_root(void)
{
    if (g_resolved == 0)
        resolve();
    return g_resolved == 1 ? g_root : NULL;
}

int tetrish_path(char *buf, size_t cap, const char *rel)
{
    if (buf == NULL || rel == NULL || cap == 0)
        return -1;

    if (rel[0] == '/')
        return snprintf(buf, cap, "%s", rel) < (int)cap ? 0 : -1;

    const char *root = tetrish_root();
    if (root == NULL)
        return -1;
    return snprintf(buf, cap, "%s/%s", root, rel) < (int)cap ? 0 : -1;
}

int rc_bind_root(const rc_key_t *keys, size_t nkeys, void *dst,
                 const char *owned_prefix, rc_defect_t *defect)
{
    char path[PATH_MAX];

    if (tetrish_path(path, sizeof path, RC_PATH) != 0)
        return RC_E_OPEN;
    return rc_bind(path, keys, nkeys, dst, owned_prefix, defect);
}
