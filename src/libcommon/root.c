/*
 * root.c - resolving the project root, once, with the answer checked.
 *
 * Contract in include/libcommon/root.h, decision in
 * docs/adr/0003-resolving-the-project-root.md.
 *
 * The marker file is sample.tetrishrc rather than .tetrishrc: .tetrishrc is
 * gitignored and `make` installs it, so a fresh clone has none, and a root
 * check that fails on a fresh clone would be a check nobody could satisfy
 * before building. sample.tetrishrc is tracked, so it is in every checkout of
 * this repository and in no other directory.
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

/* Tracked in git, so it is present in every checkout and nowhere else. */
#define ROOT_MARKER "sample.tetrishrc"

/* Filled by the first successful resolution and never cleared. A failure is
 * deliberately not remembered - see the header. */
static char g_root[PATH_MAX];

/* Is dir the project root, i.e. does it hold the marker as a regular file? */
static int has_marker(const char *dir)
{
    char probe[PATH_MAX];
    struct stat st;

    int n = snprintf(probe, sizeof probe, "%s/%s", dir, ROOT_MARKER);
    if (n <= 0 || (size_t)n >= sizeof probe)
        return 0;

    return stat(probe, &st) == 0 && S_ISREG(st.st_mode);
}

/* Make cand absolute, check it, and keep it as the answer. Returns 1 on
 * acceptance. realpath() also collapses the "." and the trailing slashes that
 * make two spellings of one directory look like two roots. */
static int accept_candidate(const char *cand)
{
    char abs[PATH_MAX];

    if (cand == NULL || cand[0] == '\0')
        return 0;
    if (realpath(cand, abs) == NULL)
        return 0;
    if (!has_marker(abs))
        return 0;

    int n = snprintf(g_root, sizeof g_root, "%s", abs);
    if (n <= 0 || (size_t)n >= sizeof g_root) {
        g_root[0] = '\0';
        return 0;
    }
    return 1;
}

/*
 * The parent of the directory holding this executable, e.g. <root> for
 * <root>/bin/session. Returns 0 on success.
 *
 * This is the step ADR 0003 finding 1 found had never once run: the previous
 * implementation read /proc/self/exe, which does not exist on darwin, so on
 * the only platform this project is built for it failed every time and the
 * caller silently fell through to the working directory. Both spellings are
 * here so the answer no longer depends on which kernel is underneath.
 */
static int exe_parent(char *out, size_t cap)
{
    char exe[PATH_MAX];

#ifdef __APPLE__
    uint32_t len = sizeof exe;
    if (_NSGetExecutablePath(exe, &len) != 0)
        return -1;
#else
    ssize_t n = readlink("/proc/self/exe", exe, sizeof exe - 1);
    if (n <= 0)
        return -1;
    exe[n] = '\0';
#endif

    /* Two components off: the file, then the directory holding it. Done by
     * hand rather than with dirname(), which may return a pointer to static
     * storage and may modify its argument - two behaviours to remember for
     * what is one strrchr each. */
    for (int i = 0; i < 2; i++) {
        char *slash = strrchr(exe, '/');
        if (slash == NULL || slash == exe)
            return -1;
        *slash = '\0';
    }

    int w = snprintf(out, cap, "%s", exe);
    return (w > 0 && (size_t)w < cap) ? 0 : -1;
}

const char *tetrish_root(void)
{
    if (g_root[0] != '\0')
        return g_root;

    /* An operator who set the variable gets exactly the directory they named
     * or an error, never a neighbour of it. */
    const char *env = getenv("TETRISD_ROOT");
    if (env != NULL && env[0] != '\0')
        return accept_candidate(env) ? g_root : NULL;

    char parent[PATH_MAX];
    if (exe_parent(parent, sizeof parent) == 0 && accept_candidate(parent))
        return g_root;

    return accept_candidate(".") ? g_root : NULL;
}

int tetrish_path(char *buf, size_t cap, const char *rel)
{
    if (buf == NULL || cap == 0)
        return -1;
    buf[0] = '\0';

    if (rel == NULL)
        return -1;

    if (rel[0] == '/') {
        int n = snprintf(buf, cap, "%s", rel);
        if (n > 0 && (size_t)n < cap)
            return 0;
        buf[0] = '\0';
        return -1;
    }

    const char *root = tetrish_root();
    if (root == NULL)
        return -1;

    int n = snprintf(buf, cap, "%s/%s", root, rel);
    if (n > 0 && (size_t)n < cap)
        return 0;

    buf[0] = '\0';
    return -1;
}

int rc_load_root(rc_directive_fn fn, void *ctx)
{
    char path[PATH_MAX];

    if (tetrish_path(path, sizeof path, RC_PATH) != 0)
        return -1;

    return rc_load(path, fn, ctx);
}
