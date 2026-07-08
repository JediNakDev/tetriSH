#ifndef TETRISD_SIGTHREAD_H
#define TETRISD_SIGTHREAD_H

/*
 * sigthread.h - signal handling for a multithreaded daemon.
 *
 * main() blocks SIGTERM/SIGHUP/SIGUSR1 (and ignores SIGPIPE) before
 * spawning any thread, so every thread inherits the mask. One dedicated
 * signal thread loops on sigwait and reacts with ordinary (non-handler)
 * code - no async-signal-safety constraints:
 *
 *   SIGTERM -> set shutdown flag, wake all threads, orderly exit
 *   SIGHUP  -> reload .tetrishrc (runtime-applicable subset)
 *   SIGUSR1 -> dump full daemon state through logship.h
 *
 * Broken connections surface as EPIPE from write() (SIGPIPE ignored) and
 * are handled by the client writer thread.
 */

void sigthread_init(void);

#endif /* TETRISD_SIGTHREAD_H */
