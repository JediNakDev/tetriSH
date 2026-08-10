/*
 * tetrisd.c - entry point.
 *
 * Author: Phatsakorn Ukanchanakitti
 */

#include <errno.h>
#include <fcntl.h>
#include <limits.h> /* PATH_MAX */
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "libtetrisutil/logmsg.h"

#include "libtetrisutil/rc.h"
#include "tetrisctl/control_plane.h"
#include "tetrisd/adminmsg.h"
#include "tetrisd/logpath.h"
#include "tetrisd/room.h"
#include "tetrisd/tetrisd.h"

#define DEFAULT_PORT 5555 /* listen_port, when .tetrishrc is silent */
#define LISTEN_BACKLOG 16

/* The port from .tetrishrc, read once in main() before any thread starts and
 * read-only afterwards. Used by listener_thread(). */
static int g_port = DEFAULT_PORT;

/* How long a session gets to exit on its own before it is killed outright. */
#define REAP_TIMEOUT_MS 500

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
typedef struct
{
    pid_t pid; /* the session process           */
    int fd;    /* admin's end of its socketpair  */
} NewSession;

/* Listener -> admin notify pipe. The admin thread always polls g_notify[0];
 * the listener writes a NewSession to g_notify[1] after each fork. This both
 * wakes the admin's poll() and delivers the new fd. */
static int g_notify[2];

/*
 * Control thread -> admin pipe, carrying one already-parsed CtlReq.
 *
 * A second pipe rather than a widened NewSession: the two flows have nothing
 * in common but their destination, and a tagged union would put a branch in
 * the hottest drain loop in the daemon to save one file descriptor.
 */
static int g_ctl_notify[2];

/*
 * Stop signal for both accepting threads (TCP listener and control plane).
 *
 * Written by the SHUTDOWN verb and by the SIGTERM/SIGINT handler; polled, and
 * deliberately NEVER read. Two threads wait on the same read end, so whichever
 * consumed the byte would leave the other blocked forever. Left in the pipe it
 * stays readable for both, permanently - which is what "stop" should mean.
 *
 * A pipe rather than a flag plus a signal because it is level-triggered: a
 * byte written before poll() is even entered still returns immediately. A
 * signal aimed at a thread about to call accept() can be lost in the gap
 * between the flag check and the syscall, and closing the listening fd from
 * another thread races the reuse of that fd number.
 */
static int g_quit[2];

/*
 * main -> admin: teardown may begin.
 *
 * Separate from g_quit because the ordering matters. If admin started closing
 * session fds while the listener was still inside fork(), the listener would
 * write a NewSession nobody ever drains - a leaked fd and an orphaned child.
 * main joins both accepting threads first, and only then writes here, so the
 * session table is provably stable before it is torn down.
 */
static int g_admin_quit[2];
static pthread_mutex_t g_stop_lock = PTHREAD_MUTEX_INITIALIZER;
static bool g_stop_requested;

/*
 * The admin thread's poll set.
 *
 * File-scope rather than local to admin_thread() because a kick removes a
 * session from outside the scan loop that used to own this array. Still
 * single-owner - only the admin thread touches these, exactly like the room
 * tables in room.c.
 */
#define ADMIN_FIXED_FDS 3 /* g_notify, g_ctl_notify, g_admin_quit */

static struct pollfd g_fds[ADMIN_FIXED_FDS + MAX_SESSIONS];
static pid_t g_pids[ADMIN_FIXED_FDS + MAX_SESSIONS];
static int g_nfds = ADMIN_FIXED_FDS;

/* ------------------------------------------------------------------ */
/* shutdown plumbing                                                   */
/* ------------------------------------------------------------------ */

/* Ask both accepting threads to stop. Safe to call more than once. */
static void request_stop(void)
{
    bool first_request = false;

    pthread_mutex_lock(&g_stop_lock);
    if (!g_stop_requested)
    {
        g_stop_requested = true;
        first_request = true;
    }
    pthread_mutex_unlock(&g_stop_lock);

    if (!first_request)
        return;

    /* Keep even non-blocking I/O outside the critical section. The mutex only
     * serialises the flag; no syscall or other lock is acquired while held. */
    (void)log_send(LOG_INFO,
                   "operation=request_stop event=shutdown_requested status=0");
    const char b = 'x';
    if (write(g_quit[1], &b, 1) < 0 && errno != EAGAIN)
        perror("tetrisd: quit pipe");
}

/*
 * Signal entry point for SIGTERM and SIGINT.
 *
 * Does nothing but write the quit pipe. Teardown calls waitpid, unlink and
 * close - none async-signal-safe - so the real work has to happen back on a
 * normal thread. This is the whole reason the quit pipe exists rather than a
 * handler that tries to clean up in place.
 */
static void on_terminate(int sig)
{
    (void)sig;
    const char b = 'x';
    ssize_t n = write(g_quit[1], &b, 1);
    (void)n; /* nothing useful to do about a failure from here */
}

static int install(int sig, void (*fn)(int))
{
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = fn;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0; /* no SA_RESTART: a blocked syscall should return */

    if (sigaction(sig, &sa, NULL) < 0)
    {
        perror("tetrisd: sigaction");
        return -1;
    }
    return 0;
}

/*
 * Wait for one child, but not forever.
 *
 * A session wedged writing to a dead client never sees the EOF that would make
 * it exit, and an unbounded waitpid would hang shutdown behind it - by which
 * point tetrisctl already has its 200 and is gone, so there is no second
 * lever. Poll briefly, then insist.
 */
static void reap_bounded(pid_t pid, int timeout_ms)
{
    const int step_ms = 10;

    for (int waited = 0; waited < timeout_ms; waited += step_ms)
    {
        pid_t r = waitpid(pid, NULL, WNOHANG);
        if (r == pid || (r < 0 && errno == ECHILD))
            return;

        struct timespec ts = {.tv_sec = 0, .tv_nsec = step_ms * 1000000L};
        nanosleep(&ts, NULL);
    }

    kill(pid, SIGKILL);
    waitpid(pid, NULL, 0);
}

/* ------------------------------------------------------------------ */
/* listener thread                                                     */
/* ------------------------------------------------------------------ */

/* Create the listening socket: socket + reuse + bind + listen. Returns the
 * fd, or -1 on failure. */
static int make_listen_socket(int port)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
    {
        perror("socket");
        return -1;
    }

    int yes = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof yes);

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons((unsigned short)port);

    if (bind(fd, (struct sockaddr *)&addr, sizeof addr) < 0)
    {
        perror("bind");
        close(fd);
        return -1;
    }
    if (listen(fd, LISTEN_BACKLOG) < 0)
    {
        perror("listen");
        close(fd);
        return -1;
    }
    return fd;
}

/*
 * Owns the listening socket: accepts clients and forks a session per client.
 * This thread is a plain dispatcher - all game work happens in the child.
 *
 * It polls rather than calling accept() directly, so that shutdown has
 * something to wake it with. See g_quit.
 */
static void *listener_thread(void *arg)
{
    (void)arg;

    int lfd = make_listen_socket(g_port);
    if (lfd < 0)
    {
        /* Nothing will ever be accepted, so do not leave the rest of the
         * daemon waiting on a listener that cannot work. */
        (void)log_send(LOG_ERROR,
                       "operation=listener_thread phase=complete port=%d "
                       "status=-1",
                       g_port);
        request_stop();
        return NULL;
    }
    (void)log_send(LOG_INFO,
                   "operation=listener_thread event=started port=%d "
                   "session_bin=%s status=0",
                   g_port, g_session_bin);

    struct pollfd p[2];
    p[0].fd = g_quit[0];
    p[0].events = POLLIN;
    p[1].fd = lfd;
    p[1].events = POLLIN;
    int status = 0;

    while (true)
    {
        p[0].revents = p[1].revents = 0;

        if (poll(p, 2, -1) < 0)
        {
            if (errno == EINTR)
                continue; /* interrupted by a signal */
            perror("poll");
            status = -1;
            break;
        }

        if (p[0].revents & POLLIN)
            break; /* checked first: quit wins */

        if (!(p[1].revents & POLLIN))
            continue;

        int cfd = accept(lfd, NULL, NULL);

        if (cfd < 0)
        {
            if (errno == EINTR)
                continue; /* interrupted by a signal */
            if (errno == EAGAIN || errno == EWOULDBLOCK)
                continue; /* client left between poll and accept */
            perror("accept");
            status = -1;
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
        if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) < 0)
        {
            perror("socketpair");
            (void)log_send(LOG_ERROR,
                           "operation=listener_thread event=session_refused "
                           "reason=socketpair status=-1");
            close(cfd);
            continue;
        }

        /*
         * The admin's end is non-blocking; the session's end (sv[1]) stays
         * blocking.
         *
         * Asymmetric because the two sides have different exposure. The admin
         * writes to every session in the daemon, so one client that stops
         * reading would fill its socketpair and block the single thread that
         * routes for every room. A session has one peer and nothing else to
         * get on with, so blocking there costs only that session.
         */
        fcntl(sv[0], F_SETFL, O_NONBLOCK);

        /* Prepare argv while every parent thread still exists. After fork(),
         * the child may call only async-signal-safe functions until exec
         * replaces it. */
        char client_buf[16], admin_buf[16];
        snprintf(client_buf, sizeof client_buf, "%d", cfd);
        snprintf(admin_buf, sizeof admin_buf, "%d", sv[1]);

        pid_t pid = fork();
        if (pid < 0)
        {
            perror("fork");
            (void)log_send(LOG_ERROR,
                           "operation=listener_thread event=session_refused "
                           "reason=fork status=-1");
            close(cfd);
            close(sv[0]);
            close(sv[1]);
            continue;
        }

        if (pid == 0)
        {
            /* ---- child: replace this process with the session binary ----
             * cfd and sv[1] stay open across exec (no CLOEXEC), so we hand the
             * session both by passing their fd numbers as arguments. exec gives
             * a clean image: none of the parent's threads/locks remain. */
            close(lfd);   /* the child never accepts   */
            close(sv[0]); /* the parent's admin end     */

            execl(g_session_bin, "session", client_buf, admin_buf,
                  (char *)NULL);

            /* write() and _exit() are async-signal-safe. Avoid stdio,
             * allocation, strerror(), or logging in this failed-exec window. */
            static const char msg[] = "tetrisd: session exec failed\n";
            ssize_t _long = write(STDERR_FILENO, msg, sizeof msg - 1);
            (void)_long;
            _exit(1);
        }

        /* ---- parent: keep listening ---- */
        close(cfd);   /* the child owns the client socket now  */
        close(sv[1]); /* the child owns its admin end now       */

        /* Register the new session with the admin thread. */
        NewSession ns = {.pid = pid, .fd = sv[0]};
        if (write(g_notify[1], &ns, sizeof ns) != (ssize_t)sizeof ns)
        {
            perror("notify admin");
            (void)log_send(LOG_ERROR,
                           "operation=listener_thread event=session_refused "
                           "session_pid=%ld reason=admin_notify status=-1",
                           (long)pid);
            close(sv[0]); /* admin will never learn of it -> drop  */
        }
        else
        {
            (void)log_send(LOG_INFO,
                           "operation=listener_thread event=session_accepted "
                           "session_pid=%ld status=0",
                           (long)pid);
        }
    }

    close(lfd);
    if (status != 0)
        request_stop();
    (void)log_send(status == 0 ? LOG_INFO : LOG_ERROR,
                   "operation=listener_thread phase=complete status=%d",
                   status);
    return NULL;
}

/* ------------------------------------------------------------------ */
/* admin thread                                                        */
/* ------------------------------------------------------------------ */

/* Index of a session fd in the poll set, or -1. */
static int session_index(int fd)
{
    for (int i = ADMIN_FIXED_FDS; i < g_nfds; i++)
        if (g_fds[i].fd == fd)
            return i;
    return -1;
}

/*
 * Remove one session: leave its room, close, reap, compact the poll set.
 *
 * Factored out because two callers need it now - the scan loop below, when a
 * session exits by itself, and a kick, which arrives on the control pipe and
 * so cannot be handled inside that loop.
 */
static void drop_session(int i)
{
    (void)log_send(LOG_INFO,
                   "operation=drop_session event=dropped session_pid=%ld fd=%d "
                   "remaining=%d status=0",
                   (long)g_pids[i], g_fds[i].fd, g_nfds - ADMIN_FIXED_FDS - 1);
    client_close(g_fds[i].fd); /* leave room, reassign owner, notify */
    close(g_fds[i].fd);
    reap_bounded(g_pids[i], REAP_TIMEOUT_MS);

    g_fds[i] = g_fds[g_nfds - 1]; /* compact the arrays */
    g_pids[i] = g_pids[g_nfds - 1];
    g_nfds--;
}

/* One control request: answer it, then carry out whatever it asked for. */
static void handle_ctl(const CtlReq *req)
{
    log_send(LOG_DEBUG, "admin command received verb=%d room=%d player=%d",
             req->verb, req->room, req->player);
    int kick_fd = -1;

    switch (ctl_dispatch(req, &kick_fd))
    {
    case CTL_AFTER_SHUTDOWN:
        /* The reply is already on the wire. Waking the accepting threads
         * is all that is left; main sequences the rest. */
        request_stop();
        break;

    case CTL_AFTER_KICK:
    {
        int i = session_index(kick_fd);
        if (i >= 0)
        {
            /* The victim has already been told (a 403 on its admin
             * socket). SIGTERM covers the case where it is wedged and
             * would never notice the socket closing. */
            kill(g_pids[i], SIGTERM);
            drop_session(i);
        }
        break;
    }

    case CTL_AFTER_NONE:
    default:
        break;
    }
    (void)log_send(LOG_INFO,
                   "operation=handle_ctl phase=complete verb=%d status=0",
                   req->verb);
}

/*
 * Close every session down, in the one place where that is safe.
 *
 * Runs only after main has joined both accepting threads, so nothing can fork
 * a new session underneath us. client_close is deliberately NOT called: its
 * job is to tell the roommates, and the roommates are being shut down in this
 * same loop.
 */
static void admin_teardown(void)
{
    (void)log_send(LOG_INFO,
                   "operation=admin_teardown event=started active_sessions=%d "
                   "status=0",
                   g_nfds - ADMIN_FIXED_FDS);
    /* Sessions the listener forked in its last moments, which never made it
     * into the poll set. Without this they would be orphaned with an open fd.
     */
    NewSession ns;
    while (read(g_notify[0], &ns, sizeof ns) == (ssize_t)sizeof ns)
    {
        close(ns.fd);
        kill(ns.pid, SIGTERM);
        reap_bounded(ns.pid, REAP_TIMEOUT_MS);
    }

    /* Control requests that arrived alongside the shutdown. Their clients are
     * waiting on a reply that is no longer coming; closing is the honest
     * answer, and it is what tetrisctl reports as "no reply from tetrisd". */
    CtlReq cr;
    while (read(g_ctl_notify[0], &cr, sizeof cr) == (ssize_t)sizeof cr)
        close(cr.fd);

    for (int i = g_nfds - 1; i >= ADMIN_FIXED_FDS; i--)
    {
        close(g_fds[i].fd); /* the session sees EOF */
        kill(g_pids[i], SIGTERM);
        reap_bounded(g_pids[i], REAP_TIMEOUT_MS);
        g_nfds--;
    }
    (void)log_send(LOG_INFO,
                   "operation=admin_teardown phase=complete status=0");
}

/*
 * Owns the room table: assigns room numbers and routes messages between the
 * client sessions. Multiplexes every session's admin socket (plus the notify
 * pipes) with one poll() - single thread, no locks on the room table.
 */
static void *admin_thread(void *arg)
{
    (void)log_send(LOG_INFO,
                   "operation=admin_thread event=started capacity=%d status=0",
                   MAX_SESSIONS);
    (void)arg;

    g_fds[0].fd = g_notify[0];
    g_fds[0].events = POLLIN;
    g_fds[1].fd = g_ctl_notify[0];
    g_fds[1].events = POLLIN;
    g_fds[2].fd = g_admin_quit[0];
    g_fds[2].events = POLLIN;
    g_nfds = ADMIN_FIXED_FDS;

    for (;;)
    {
        if (poll(g_fds, g_nfds, -1) < 0)
        {
            if (errno == EINTR)
                continue;
            perror("poll");
            break;
        }

        /* (0) teardown, before anything else: once main says the accepting
         * threads are joined, there is nothing left worth servicing. */
        if (g_fds[2].revents & POLLIN)
            break;

        /* (1) new session registrations from the listener */
        if (g_fds[0].revents & POLLIN)
        {
            NewSession ns;
            while (read(g_notify[0], &ns, sizeof ns) == (ssize_t)sizeof ns)
            {
                if (g_nfds <= ADMIN_FIXED_FDS + MAX_SESSIONS - 1)
                {
                    g_fds[g_nfds].fd = ns.fd;
                    g_fds[g_nfds].events = POLLIN;
                    g_fds[g_nfds].revents = 0;
                    g_pids[g_nfds] = ns.pid;
                    g_nfds++;
                    client_add(ns.fd,
                               ns.pid); /* register with the room module */
                }
                else
                {
                    close(ns.fd); /* table full: drop (TODO: reject client) */
                }
            }
        }

        /* (2) admin commands from the control plane */
        if (g_fds[1].revents & POLLIN)
        {
            CtlReq cr;
            while (read(g_ctl_notify[0], &cr, sizeof cr) == (ssize_t)sizeof cr)
                handle_ctl(&cr);
        }

        /* (3) messages / hangups from sessions */
        for (int i = ADMIN_FIXED_FDS; i < g_nfds; i++)
        {
            if (!(g_fds[i].revents & (POLLIN | POLLHUP | POLLERR)))
                continue;

            AdminMsg msg;
            int r = adminmsg_read(g_fds[i].fd, &msg);

            if (r == 1)
            {
                client_handle(g_fds[i].fd, &msg); /* route the room command */
                continue;
            }

            /* r == 0 (session exited) or error -> drop this session */
            drop_session(i);
            i--; /* re-check the slot we moved in */
        }

        /*
         * (4) sessions that stopped draining their socketpair.
         *
         * room.c writes to these fds from inside its broadcasts and cannot
         * close them - this thread owns the poll set - so it records them and
         * we do it here, after the scan loop, where compacting g_fds is safe.
         *
         * Dropped rather than retried: the admin's ends are non-blocking so
         * that one stuck client cannot stall routing for every room, and a
         * peer that has let its buffer fill is not slow, it is gone.
         */
        for (;;)
        {
            /* Score and game-over messages can arrive from every member of a
             * room in one poll batch. Publish only the final standings state
             * from that batch instead of filling every session socketpair
             * with intermediate snapshots. */
            room_flush_updates();

            int fd = client_take_wedged();
            if (fd < 0)
                break;
            do
            {
                int i = session_index(fd);
                if (i >= 0)
                    drop_session(i);
                fd = client_take_wedged();
            } while (fd >= 0);
            /* Dropping a batch changes room standings. Loop once more to
             * publish that state before poll() can sleep indefinitely. */
        }
    }

    admin_teardown();
    (void)log_send(LOG_INFO, "operation=admin_thread phase=complete status=0");
    return NULL;
}

/* ------------------------------------------------------------------ */
/* entry point                                                         */
/* ------------------------------------------------------------------ */

/*
 * Work out where tetriSH is installed, and make every later path absolute.
 *
 * Order of preference:
 *   1. $TETRISH_ROOT, if the caller set it - an explicit override always wins.
 *   2. The directory above our own executable. We live at <root>/bin/tetrisd,
 *      so /proc/self/exe gives the answer no matter what the cwd is. This is
 *      what makes `dspawn tetrisd` work without the caller knowing anything.
 *   3. ".", for a plain run from the repo root.
 *
 * The result is exported back into the environment so the forked session
 * inherits it and resolves auth/private_key.pem the same way (see session.c).
 */
static void resolve_root(void)
{
    /* Sized below PATH_MAX so appending "/bin/session" cannot truncate. */
    char root[PATH_MAX - 32];
    const char *env = getenv("TETRISH_ROOT");

    if (env != NULL && env[0] != '\0')
    {
        snprintf(root, sizeof root, "%s", env);
    }
    else
    {
        char exe[PATH_MAX - 32];
        ssize_t n = readlink("/proc/self/exe", exe, sizeof exe - 1);
        if (n > 0)
        {
            exe[n] = '\0';
            /* strip "/tetrisd", then strip "/bin" */
            char *slash = strrchr(exe, '/');
            if (slash)
                *slash = '\0';
            slash = strrchr(exe, '/');
            if (slash)
                *slash = '\0';
            snprintf(root, sizeof root, "%s", exe[0] ? exe : "/");
        }
        else
        {
            snprintf(root, sizeof root, ".");
        }
        /* Children need it too, and only we know what we worked out. */
        setenv("TETRISH_ROOT", root, 1);
    }

    snprintf(g_session_bin, sizeof g_session_bin, "%s/bin/session", root);
}

int main(void)
{
    /* Writing to a socket whose peer already died must not kill us. */
    signal(SIGPIPE, SIG_IGN);

    resolve_root();

    /* After resolve_root() for the same reason as the logger below: the rc
     * file is looked up under TETRISH_ROOT, which that call is what sets. */
    if (rc_get_int("listen_port", DEFAULT_PORT, 1, 65535, &g_port) !=
        RC_VALUE_FOUND)
    {
        fprintf(stderr, "tetrisd: %s: bad listen_port\n", RC_PATH);
        return 1;
    }

    /* After resolve_root(), never before: that call is what puts TETRISH_ROOT
     * in the environment, and the socket path hangs off it. atexit rather than
     * a close at the end of main, so the error returns below still hand over
     * this process's drop count. */
    (void)log_open_configured();
    atexit(log_close);
    (void)log_send(LOG_INFO,
                   "operation=main event=started program=tetrisd port=%d "
                   "session_bin=%s status=0",
                   g_port, g_session_bin);

    if (pipe(g_notify) < 0 || pipe(g_ctl_notify) < 0 || pipe(g_quit) < 0 ||
        pipe(g_admin_quit) < 0)
    {
        perror("pipe");
        (void)log_send(LOG_ERROR,
                       "operation=main phase=complete program=tetrisd status=1 "
                       "reason=pipe");
        return 1;
    }
    /* Non-blocking read ends so the admin can drain all pending registrations
     * and commands without the final read() blocking. The quit pipes are read
     * only by poll(), never by read(), so their mode does not matter - but the
     * write end of g_quit is set non-blocking so a signal handler firing
     * repeatedly can never block inside write(). */
    fcntl(g_notify[0], F_SETFL, O_NONBLOCK);
    fcntl(g_ctl_notify[0], F_SETFL, O_NONBLOCK);
    fcntl(g_quit[1], F_SETFL, O_NONBLOCK);

    /* Same teardown for `tetrisctl shutdown`, `kill -TERM` and Ctrl-C. */
    if (install(SIGTERM, on_terminate) < 0 || install(SIGINT, on_terminate) < 0)
    {
        (void)log_send(LOG_ERROR,
                       "operation=main phase=complete program=tetrisd status=1 "
                       "reason=signal");
        return 1;
    }

    char sock_path[PATH_MAX];
    ctl_socket_path(sock_path, sizeof sock_path);

    if (ctl_open(sock_path, g_quit[0], g_quit[1], g_ctl_notify[1]) < 0)
    {
        return 1;
    }
    log_send(LOG_DEBUG, "tetrisd control plane ready socket=%s", sock_path);

    pthread_t listener, admin, ctl;
    int rc;

    rc = pthread_create(&admin, NULL, admin_thread, NULL);
    if (rc != 0)
    {
        fprintf(stderr, "pthread_create admin: %s\n", strerror(rc));
        (void)log_send(LOG_ERROR,
                       "operation=main phase=complete program=tetrisd status=1 "
                       "reason=admin_thread");
        return 1;
    }

    rc = pthread_create(&listener, NULL, listener_thread, NULL);
    if (rc != 0)
    {
        fprintf(stderr, "pthread_create listener: %s\n", strerror(rc));
        (void)log_send(LOG_ERROR,
                       "operation=main phase=complete program=tetrisd status=1 "
                       "reason=listener_thread");
        return 1;
    }

    rc = pthread_create(&ctl, NULL, ctl_thread, NULL);
    if (rc != 0)
    {
        fprintf(stderr, "pthread_create ctl: %s\n", strerror(rc));
        (void)log_send(LOG_ERROR,
                       "operation=main phase=complete program=tetrisd status=1 "
                       "reason=ctl_thread");
        return 1;
    }

    /*
     * Shutdown is sequenced here, and the order is the correctness argument.
     *
     * Both accepting threads are joined first, so by the time admin is told to
     * tear down, nothing can fork a session or accept a command underneath it.
     * The room table is then provably stable while it is being dismantled.
     */
    pthread_join(listener, NULL);
    pthread_join(ctl, NULL);

    const char b = 'x';
    if (write(g_admin_quit[1], &b, 1) < 0)
        perror("tetrisd: admin quit pipe");

    pthread_join(admin, NULL);
    (void)log_send(LOG_INFO,
                   "operation=main phase=complete program=tetrisd status=0");
    return 0;
}
