/*
 * tetrisd.c - entry point.
 *
 * Author: Phatsakorn Ukanchanakitti
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <pthread.h>
#include <sys/socket.h>
#include <netinet/in.h>

#include "tetrisd/tetrisd.h"

#define TETRISD_PORT   5555            /* TODO: read from .tetrishrc */
#define LISTEN_BACKLOG 16
#define SESSION_BIN    "bin/session"   /* exec'd per client; path is cwd-relative */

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

        /* TODO: create the admin IPC channel for this session before fork */

        pid_t pid = fork();
        if (pid < 0) {
            perror("fork");
            close(cfd);
            continue;
        }

        if (pid == 0) {
            /* ---- child: replace this process with the session binary ----
             * cfd stays open across exec (no CLOEXEC), so we hand the session
             * the client socket by passing its fd number as an argument. exec
             * gives a clean image: none of the parent's threads/locks remain. */
            close(lfd);            /* the child never accepts */

            char fdbuf[16];
            snprintf(fdbuf, sizeof fdbuf, "%d", cfd);
            execl(SESSION_BIN, "session", fdbuf, (char *)NULL);

            perror("execl session");   /* only reached if exec failed */
            _exit(1);
        }

        /* ---- parent: keep listening ---- */
        close(cfd);                /* the child owns the client socket now */

        /* TODO: hand pid (+ IPC endpoint) to the admin thread */
    }

    close(lfd);
    return NULL;
}

/*
 * Owns the room table: assigns room numbers and routes messages between the
 * client sessions (create / join / leave / start room, garbage).
 */
static void *admin_thread(void *arg) {
    (void)arg;

    /* TODO: wait for messages from the client sessions */
    /* TODO: handle room commands and route garbage to the right session */

    return NULL;
}

int main() {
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