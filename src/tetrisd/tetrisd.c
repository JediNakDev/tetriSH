/*
 * tetrisd.c - entry point.
 *
 * Author: Phatsakorn Ukanchanakitti
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <unistd.h>
#include <pthread.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <sys/types.h>
#include <netinet/in.h>
#include <limits.h>   /* PATH_MAX */

#include "tetrisd/tetrisd.h"
#include "tetrisd/adminmsg.h"
#include "tetrisd/room.h"

#define TETRISD_PORT   5555            /* TODO: read from .tetrishrc */
#define LISTEN_BACKLOG 16

/*
 * Absolute path to the session binary, resolved once at startup by
 * resolve_root(). It CANNOT be a cwd-relative literal: bin/dspawn daemonises
 * us with chdir("/") and stderr on /dev/null, so "bin/session" became
 * "/bin/session", every exec failed, and the only evidence - "execl session:
 * No such file or directory" - went straight to the bit bucket. The client
 * just saw a socket that accepted and then did nothing.
 */
static char g_session_bin[PATH_MAX];
/* MAX_SESSIONS / MAX_ROOMS / MAX_ROOM_MEMBERS come from tetrisd.h */

/* One new session, announced by the listener thread to the admin thread. */
typedef struct {
    pid_t pid;   /* the session process           */
    int   fd;    /* admin's end of its socketpair  */
} NewSession;

/* Listener -> admin notify pipe. The admin thread always polls g_notify[0];
 * the listener writes a NewSession to g_notify[1] after each fork. This both
 * wakes the admin's poll() and delivers the new fd. */
static int g_notify[2];

/* ------------------------------------------------------------------ */
/* listener thread                                                     */
/* ------------------------------------------------------------------ */

/* Create the listening socket: socket + reuse + bind + listen. Returns the
 * fd, or -1 on failure. */
static int make_listen_socket(int port) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) { perror("socket"); return -1; }

    int yes = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof yes);

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof addr);
    addr.sin_family      = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port        = htons((unsigned short)port);

    if (bind(fd, (struct sockaddr *)&addr, sizeof addr) < 0) {
        perror("bind"); close(fd); return -1;
    }
    if (listen(fd, LISTEN_BACKLOG) < 0) {
        perror("listen"); close(fd); return -1;
    }
    return fd;
}

/*
 * Owns the listening socket: accepts clients and forks a session per client.
 * This thread is a plain dispatcher - all game work happens in the child.
 */
static void *listener_thread(void *arg) {
    (void)arg;

    int lfd = make_listen_socket(TETRISD_PORT);
    if (lfd < 0) return NULL;

    while (true) {
        int cfd = accept(lfd, NULL, NULL);

        if (cfd < 0) {
            if (errno == EINTR) continue;   /* interrupted by a signal */
            perror("accept");
            break;
        }
        
        /* Admin <-> session IPC channel, created BEFORE fork so both the
         * parent (admin end) and child (session end) inherit it. Pre-connected
         * UNIX-domain pair.
         *
         * SOCK_STREAM, not SOCK_DGRAM: the admin thread learns that a session
         * died only from this fd, and on macOS a datagram socketpair never
         * wakes a blocked poll() when its peer closes. Message boundaries come
         * from adminmsg_read/adminmsg_write instead. See adminmsg.h. */
        int sv[2];
        if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) < 0) {
            perror("socketpair");
            close(cfd);
            continue;
        }

        pid_t pid = fork();
        if (pid < 0) {
            perror("fork");
            close(cfd);
            close(sv[0]);
            close(sv[1]);
            continue;
        }

        if (pid == 0) {
            /* ---- child: replace this process with the session binary ----
             * cfd and sv[1] stay open across exec (no CLOEXEC), so we hand the
             * session both by passing their fd numbers as arguments. exec gives
             * a clean image: none of the parent's threads/locks remain. */
            close(lfd);            /* the child never accepts   */
            close(sv[0]);          /* the parent's admin end     */

            char client_buf[16], admin_buf[16];
            snprintf(client_buf, sizeof client_buf, "%d", cfd);
            snprintf(admin_buf, sizeof admin_buf, "%d", sv[1]);
            execl(g_session_bin, "session", client_buf, admin_buf, (char *)NULL);

            fprintf(stderr, "tetrisd: exec %s: %s\n",
                    g_session_bin, strerror(errno));
            _exit(1);
        }

        /* ---- parent: keep listening ---- */
        close(cfd);                /* the child owns the client socket now  */
        close(sv[1]);              /* the child owns its admin end now       */

        /* Register the new session with the admin thread. */
        NewSession ns = { .pid = pid, .fd = sv[0] };
        if (write(g_notify[1], &ns, sizeof ns) != (ssize_t)sizeof ns) {
            perror("notify admin");
            close(sv[0]);          /* admin will never learn of it -> drop  */
        }
    }

    close(lfd);
    return NULL;
}

/* ------------------------------------------------------------------ */
/* admin thread                                                        */
/* ------------------------------------------------------------------ */

/*
 * Owns the room table: assigns room numbers and routes messages between the
 * client sessions. Multiplexes every session's admin socket (plus the notify
 * pipe) with one poll() - single thread, no locks on the room table.
 */
static void *admin_thread(void *arg) {
    (void)arg;

    struct pollfd fds[MAX_SESSIONS + 1];
    pid_t         pids[MAX_SESSIONS + 1];   /* parallel to fds; [0] unused */
    int n = 1;                              /* fds[0] = notify pipe        */

    fds[0].fd     = g_notify[0];
    fds[0].events = POLLIN;

    for (;;) {
        if (poll(fds, n, -1) < 0) {
            if (errno == EINTR) continue;
            perror("poll");
            break;
        }

        /* (1) new session registrations from the listener */
        if (fds[0].revents & POLLIN) {
            NewSession ns;
            while (read(g_notify[0], &ns, sizeof ns) == (ssize_t)sizeof ns) {
                if (n <= MAX_SESSIONS) {
                    fds[n].fd      = ns.fd;
                    fds[n].events  = POLLIN;
                    fds[n].revents = 0;
                    pids[n]        = ns.pid;
                    n++;
                    client_add(ns.fd, ns.pid);   /* register with the room module */
                } else {
                    close(ns.fd);   /* table full: drop (TODO: reject client) */
                }
            }
        }

        /* (2) messages / hangups from sessions */
        for (int i = 1; i < n; i++) {
            if (!(fds[i].revents & (POLLIN | POLLHUP | POLLERR)))
                continue;

            AdminMsg msg;
            int r = adminmsg_read(fds[i].fd, &msg);

            if (r == 1) {
                client_handle(fds[i].fd, &msg);   /* route the room command */
                continue;
            }

            /* r == 0 (session exited) or error -> drop this session */
            client_close(fds[i].fd);     /* leave room, reassign owner, notify */
            close(fds[i].fd);
            waitpid(pids[i], NULL, 0);   /* reap the zombie */

            fds[i]  = fds[n - 1];        /* compact the arrays */
            pids[i] = pids[n - 1];
            n--;
            i--;                          /* re-check the slot we moved in */
        }
    }

    return NULL;
}

/* ------------------------------------------------------------------ */
/* entry point                                                         */
/* ------------------------------------------------------------------ */

/*
 * Work out where tetriSH is installed, and make every later path absolute.
 *
 * Order of preference:
 *   1. $TETRISD_ROOT, if the caller set it - an explicit override always wins.
 *   2. The directory above our own executable. We live at <root>/bin/tetrisd,
 *      so /proc/self/exe gives the answer no matter what the cwd is. This is
 *      what makes `dspawn tetrisd` work without the caller knowing anything.
 *   3. ".", for a plain run from the repo root.
 *
 * The result is exported back into the environment so the forked session
 * inherits it and resolves auth/private_key.pem the same way (see session.c).
 */
static void resolve_root(void) {
    /* Sized below PATH_MAX so appending "/bin/session" cannot truncate. */
    char root[PATH_MAX - 32];
    const char *env = getenv("TETRISD_ROOT");

    if (env != NULL && env[0] != '\0') {
        snprintf(root, sizeof root, "%s", env);
    } else {
        char exe[PATH_MAX - 32];
        ssize_t n = readlink("/proc/self/exe", exe, sizeof exe - 1);
        if (n > 0) {
            exe[n] = '\0';
            /* strip "/tetrisd", then strip "/bin" */
            char *slash = strrchr(exe, '/');
            if (slash) *slash = '\0';
            slash = strrchr(exe, '/');
            if (slash) *slash = '\0';
            snprintf(root, sizeof root, "%s", exe[0] ? exe : "/");
        } else {
            snprintf(root, sizeof root, ".");
        }
        /* Children need it too, and only we know what we worked out. */
        setenv("TETRISD_ROOT", root, 1);
    }

    snprintf(g_session_bin, sizeof g_session_bin, "%s/bin/session", root);
}

int main(void) {
    /* Writing to a socket whose peer already died must not kill us. */
    signal(SIGPIPE, SIG_IGN);

    resolve_root();

    if (pipe(g_notify) < 0) {
        perror("pipe");
        return 1;
    }
    /* Non-blocking read end so the admin can drain all pending registrations
     * without the final read() blocking. */
    fcntl(g_notify[0], F_SETFL, O_NONBLOCK);

    pthread_t listener, admin;
    int rc;

    rc = pthread_create(&admin, NULL, admin_thread, NULL);
    if (rc != 0) {
        fprintf(stderr, "pthread_create admin: %s\n", strerror(rc));
        return 1;
    }

    rc = pthread_create(&listener, NULL, listener_thread, NULL);
    if (rc != 0) {
        fprintf(stderr, "pthread_create listener: %s\n", strerror(rc));
        return 1;
    }

    pthread_join(listener, NULL);
    pthread_join(admin, NULL);
    return 0;
}
