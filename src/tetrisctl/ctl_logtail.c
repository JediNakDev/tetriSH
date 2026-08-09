/*
 * ctl_logtail.c - reopen-on-truncate-or-rotate tail of one file, in a
 * bounded ring.
 *
 * Author: see ctl_logtail.h.
 */

#include "tetrisctl/ctl_logtail.h"

#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

/* Read at most this much past the end of the file that existed at open time,
 * so attaching to a large pre-existing log does not read it in full - only
 * this much of its tail, plus everything appended from here on. */
#define LOGTAIL_SEEK_BACK (64 * 1024)

/* One read() per poll is capped to this many bytes, so a log growing very
 * fast still bounds one poll's work; the rest is picked up on the next
 * call. */
#define LOGTAIL_READ_CHUNK 8192

struct ctl_logtail
{
    char path[PATH_MAX];
    int fd;       /* -1 when not open (missing, or not yet tried) */
    off_t offset; /* bytes already consumed from the current fd */
    dev_t dev;    /* identity of the fd's inode, so a same-size replacement */
    ino_t ino;    /* at the same path (rotation) is still detected */
    bool missing;

    /* A line seen only up to its first '\n' this poll is held here rather
     * than emitted, so it is picked up whole on a later poll instead of
     * appearing twice or truncated. */
    char partial[LOGTAIL_LINE_LEN];
    size_t partial_len;

    char lines[LOGTAIL_RING_LINES][LOGTAIL_LINE_LEN];
    int count; /* populated ring slots, saturates at LOGTAIL_RING_LINES */
    int next;  /* ring slot the next completed line writes to */
};

/** Appends one completed line to the ring, evicting the oldest once full.
 * Called by ctl_logtail_poll() at every '\n' it finds. */
static void ring_push(ctl_logtail_t *t, const char *line)
{
    snprintf(t->lines[t->next], LOGTAIL_LINE_LEN, "%s", line);
    t->next = (t->next + 1) % LOGTAIL_RING_LINES;
    if (t->count < LOGTAIL_RING_LINES)
        t->count++;
}

/* Opens t->path fresh and positions the read cursor at start_offset. Returns
 * 0 and sets t->fd/t->offset/t->dev/t->ino/t->missing, or -1 (t->fd stays -1)
 * if the file could not be opened - a missing file and a permission error
 * are one thing to every caller here: "not readable right now, try again
 * later." No lseek(): every read in this file is a pread() at an explicit
 * offset, so the fd's own file position is never consulted. */
static int open_at(ctl_logtail_t *t, off_t start_offset)
{
    int fd = open(t->path, O_RDONLY);
    if (fd < 0)
        return -1;

    struct stat st;
    if (fstat(fd, &st) != 0)
    {
        close(fd);
        return -1;
    }

    t->fd = fd;
    t->offset = start_offset;
    t->dev = st.st_dev;
    t->ino = st.st_ino;
    t->partial_len = 0;
    t->missing = false;
    return 0;
}

/* First attach (or re-attach after the file was missing): seeks back a
 * bounded distance from the current end, so an already-large log is not read
 * in full just because tetrisctl happened to start after it grew. */
static void try_open(ctl_logtail_t *t)
{
    if (t->fd >= 0)
        return;

    struct stat st;
    off_t size = (stat(t->path, &st) == 0) ? st.st_size : 0;
    off_t start = size > LOGTAIL_SEEK_BACK ? size - LOGTAIL_SEEK_BACK : 0;

    if (open_at(t, start) != 0)
        t->missing = true;
}

ctl_logtail_t *ctl_logtail_open(const char *path)
{
    ctl_logtail_t *t = calloc(1, sizeof *t);
    if (t == NULL)
        return NULL;

    snprintf(t->path, sizeof t->path, "%s", path);
    t->fd = -1;
    t->missing = true; /* corrected by the first ctl_logtail_poll() */
    return t;
}

void ctl_logtail_poll(ctl_logtail_t *t)
{
    try_open(t);
    if (t->fd < 0)
        return;

    struct stat fd_st;
    if (fstat(t->fd, &fd_st) != 0)
    {
        close(t->fd);
        t->fd = -1;
        t->missing = true;
        return;
    }

    /*
     * Truncation and rotation are different events, caught two different
     * ways, because a renamed-away file's fd sees no change at all: the
     * kernel does not shrink it just because the path now points elsewhere.
     *
     * Truncation is the fd's OWN size going backwards - the same inode,
     * shrunk in place (or by a fresh O_TRUNC create at the same path, which
     * reuses nothing of the old fd).
     *
     * Rotation is the PATH now naming a different inode than the fd's own -
     * caught by stat()-ing the path fresh and comparing identity, which is
     * the only way to notice a rename out from under an already-open fd.
     * A path that currently does not stat (mid-rotation, or unlink-based
     * rotation) is not treated as a rotation - the old fd keeps draining
     * until the path's inode changes to something else.
     */
    bool truncated = fd_st.st_size < t->offset;

    struct stat path_st;
    bool rotated = stat(t->path, &path_st) == 0 &&
                  (path_st.st_dev != t->dev || path_st.st_ino != t->ino);

    if (truncated || rotated)
    {
        close(t->fd);
        t->fd = -1;
        /* Read from the start, not seek-back: a file that just shrank or
         * rotated is presumed to be starting over, not to be the same large
         * log this tailer already sampled the tail of. */
        if (open_at(t, 0) != 0)
        {
            t->missing = true;
            return;
        }
        if (fstat(t->fd, &fd_st) != 0)
        {
            close(t->fd);
            t->fd = -1;
            t->missing = true;
            return;
        }
    }

    if (fd_st.st_size <= t->offset)
        return; /* nothing new */

    char chunk[LOGTAIL_READ_CHUNK];
    ssize_t r = pread(t->fd, chunk, sizeof chunk, t->offset);
    if (r < 0)
    {
        close(t->fd);
        t->fd = -1;
        t->missing = true;
        return;
    }
    if (r == 0)
        return; /* size check raced a concurrent truncation; try again next poll */

    t->offset += r;

    for (ssize_t i = 0; i < r; i++)
    {
        char c = chunk[i];
        if (c == '\n')
        {
            t->partial[t->partial_len] = '\0';
            ring_push(t, t->partial);
            t->partial_len = 0;
        }
        else if (t->partial_len + 1 < sizeof t->partial)
        {
            t->partial[t->partial_len++] = c;
        }
        /* else: this line is longer than LOGTAIL_LINE_LEN - 1. The overflow
         * is dropped silently; the line, once its '\n' arrives, is pushed
         * truncated rather than not at all. */
    }
}

bool ctl_logtail_missing(const ctl_logtail_t *t)
{
    return t->missing;
}

int ctl_logtail_lines(const ctl_logtail_t *t, const char *out[], int max)
{
    int n = t->count < max ? t->count : max;

    /* The ring holds up to LOGTAIL_RING_LINES, oldest overwritten first.
     * When the caller wants fewer than that, drop the OLDEST of what is
     * held - the caller wants the tail, not the head. */
    int skip = t->count - n;
    int start = t->count < LOGTAIL_RING_LINES ? 0 : t->next;

    for (int i = 0; i < n; i++)
    {
        int idx = (start + skip + i) % LOGTAIL_RING_LINES;
        out[i] = t->lines[idx];
    }
    return n;
}

void ctl_logtail_close(ctl_logtail_t *t)
{
    if (t == NULL)
        return;
    if (t->fd >= 0)
        close(t->fd);
    free(t);
}
