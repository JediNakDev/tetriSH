/**
 * @file rc.c
 * @brief The whole .tetrishrc reader: one key, by name, off one snapshot.
 */

#include "libcommon/rc.h"

#include <ctype.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* The file as it was when this process first asked for a directive, NUL
 * terminated. NULL means "not read yet"; g_no_file is what says the last read
 * found nothing to read, which is a different answer (RC_NO_FILE). */
static char *g_text;
static int g_no_file;

/* Skip leading whitespace, returning a pointer into s. */
static char *lstrip(char *s)
{
    while (*s != '\0' && isspace((unsigned char)*s))
        s++;
    return s;
}

/* Trim trailing whitespace from s in place. */
static void rstrip(char *s)
{
    size_t n = strlen(s);
    while (n > 0 && isspace((unsigned char)s[n - 1]))
        s[--n] = '\0';
}

/* Where the checkout is: exported by tetrish, re-exported by tetrisd. "." when
 * nobody set it. Called to find the rc file. */
static const char *root(void)
{
    const char *env = getenv("TETRISD_ROOT");
    return (env != NULL && env[0] != '\0') ? env : ".";
}

/*
 * Read the whole file into g_text, once.
 *
 * Whole-file rather than per-key because the snapshot is the point: a reader
 * that opened the file for every key could see a value written after the one
 * it read a moment ago, and half its configuration would be from before an
 * edit and half from after. Called before every lookup; every call after the
 * first returns immediately.
 */
static void snapshot(void)
{
    if (g_text != NULL || g_no_file)
        return;

    char path[PATH_MAX];
    snprintf(path, sizeof path, "%s/%s", root(), RC_PATH);

    FILE *f = fopen(path, "r");
    if (f == NULL) {
        g_no_file = 1;
        return;
    }

    size_t len = 0, cap = 4096;
    char *text = malloc(cap);
    while (text != NULL) {
        len += fread(text + len, 1, cap - len - 1, f);
        if (len + 1 < cap)
            break; /* short read: that was the end of the file */

        cap *= 2;
        char *grown = realloc(text, cap);
        if (grown == NULL) {
            free(text);
            text = NULL;
            break;
        }
        text = grown;
    }
    fclose(f);

    /* Out of memory lands on the same answer as a file that could not be
     * opened, which is the right one: a reader that cannot see the file must
     * not be told its keys are merely absent. */
    if (text == NULL)
        g_no_file = 1;
    else
        text[len] = '\0';
    g_text = text;
}

void rc_reload(void)
{
    free(g_text);
    g_text = NULL;
    g_no_file = 0;
}

/* The lookup itself, with no fallback applied. Called by rc_get(). */
static int lookup(const char *key, char *out, size_t cap)
{
    snapshot();
    if (g_text == NULL)
        return RC_NO_FILE;

    int found = 0;
    const char *at = g_text;
    while (*at != '\0') {
        const char *nl = strchr(at, '\n');
        size_t n = nl != NULL ? (size_t)(nl - at) : strlen(at);

        char line[PATH_MAX + 64];
        if (n < sizeof line) {
            memcpy(line, at, n);
            line[n] = '\0';
            line[strcspn(line, "\r")] = '\0';

            char *name = lstrip(line);
            char *eq = strchr(name, '=');
            /* Skipped: blank lines, comments, and anything that is not
             * key=value - a bare shell command, or PATH=, both of which belong
             * to the shell and not to us. */
            if (*name != '\0' && *name != '#' && eq != NULL) {
                *eq = '\0';
                rstrip(name);
                if (strcmp(name, key) == 0) {
                    char *value = lstrip(eq + 1);
                    rstrip(value);

                    /* Last one wins, including over an earlier bad value:
                     * the bottom line of the file is the one in force. */
                    if (value[0] == '\0' || strlen(value) >= cap) {
                        found = -1;
                    } else {
                        memcpy(out, value, strlen(value) + 1);
                        found = 1;
                    }
                }
            }
        }

        if (nl == NULL)
            break;
        at = nl + 1;
    }

    return found;
}

int rc_get(const char *key, const char *fallback, char *out, size_t cap)
{
    int found = lookup(key, out, cap);

    if (found != 1 && fallback != NULL)
        snprintf(out, cap, "%s", fallback);
    return found;
}

int rc_get_int(const char *key, long lo, long hi, int *out)
{
    char value[64];

    int found = lookup(key, value, sizeof value);
    if (found != 1)
        return found; /* absent, no file, or too long to be a number */

    char *end;
    long n = strtol(value, &end, 10);
    /* Whole-string: "30s" is a typo, not the number 30. */
    if (end == value || *end != '\0' || n < lo || n > hi)
        return -1;

    if (out != NULL)
        *out = (int)n;
    return 1;
}

int rc_get_bool(const char *key, int *out)
{
    static const char *const yes[] = {"on", "yes", "true", "1"};
    static const char *const no[] = {"off", "no", "false", "0"};
    char value[16];

    int found = lookup(key, value, sizeof value);
    if (found != 1)
        return found;

    for (size_t i = 0; i < sizeof yes / sizeof yes[0]; i++) {
        if (strcasecmp(value, yes[i]) == 0) {
            *out = 1;
            return 1;
        }
        if (strcasecmp(value, no[i]) == 0) {
            *out = 0;
            return 1;
        }
    }
    return -1;
}
