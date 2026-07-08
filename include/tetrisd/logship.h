#ifndef TETRISD_LOGSHIP_H
#define TETRISD_LOGSHIP_H

/*
 * logship.h - non-blocking log forwarding to tetrislogd.
 *
 * log() from any thread does a non-blocking push into an in-process ring
 * buffer (own lock, held only for the push; drops + counts when full). A
 * dedicated shipper thread drains the ring and forwards records over a
 * Unix DATAGRAM socket (the .tetrishrc log_ipc path) with non-blocking
 * sendto; EAGAIN or a missing peer = drop + count. Connectionless, so a
 * tetrislogd restart needs no reconnect logic here.
 *
 * Game-critical threads therefore never block on logging, and the local
 * drop counter is queryable via the control plane.
 */

void logship_init(void);

#endif /* TETRISD_LOGSHIP_H */
