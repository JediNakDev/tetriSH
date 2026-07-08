#ifndef TETRISD_H
#define TETRISD_H

/*
 * tetrisd.h - shared internal declarations for the tetris game daemon.
 *
 * Holds the daemon-wide config (parsed from .tetrishrc) and documents the
 * global concurrency contract that every module must respect.
 *
 * Thread inventory:
 *   main/listener   x1          blocks on accept() (TCP)      [listener.h]
 *   client reader   x1/client   blocks on session_recv        [client.h]
 *   client writer   x1/client   blocks on send-queue condvar  [client.h]
 *   room ticker     x1/room     nanosleep-paced tick          [room.h]
 *   garbage router  x1          blocks on read(garbage pipe)  [garbage.h]
 *   log shipper     x1          blocks on ring condvar        [logship.h]
 *   ctl listener    x1          blocks on accept() (unix)     [ctl.h]
 *   signal thread   x1          blocks on sigwait             [sigthread.h]
 *
 * Global lock acquisition order (never acquire in the reverse direction):
 *   rooms_table_lock -> room->mutex -> client->queue_lock
 * The log ring's lock is standalone: it is only ever held for the duration
 * of a non-blocking push or drain, never together with the locks above.
 *
 * Rules:
 *   - Never hold any mutex across a blocking syscall.
 *   - Cross-room effects (battle royale garbage) go through the garbage
 *     pipe; no thread ever holds two room mutexes at once.
 */

#endif /* TETRISD_H */
