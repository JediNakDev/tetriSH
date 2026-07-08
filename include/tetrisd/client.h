#ifndef TETRISD_CLIENT_H
#define TETRISD_CLIENT_H

/*
 * client.h - per-client connection state and its two threads.
 *
 * client_t: fd, libtetrissh session, player id, and a bounded send queue
 * (queue_lock + condvar). Two threads per client:
 *
 *   reader: blocks on session_recv, hands each decrypted HTTTP message to
 *           dispatch.h. May take rooms_table_lock -> room->mutex.
 *   writer: blocks on the queue condvar, drains the queue into
 *           session_send. Holds only client->queue_lock, and never while
 *           writing to the socket.
 *
 * Slow-client policy: producers (ticker, dispatch) only enqueue; if the
 * queue is full the oldest STATE frame is dropped so the room never stalls
 * on one unresponsive client.
 */

void client_init(void);

#endif /* TETRISD_CLIENT_H */
