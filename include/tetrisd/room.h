#ifndef TETRISD_ROOM_H
#define TETRISD_ROOM_H

/*
 * room.h - rooms table, room state, and the per-room ticker thread.
 *
 * room_t: mutex, players[], and the authoritative libtetrisbrain board per
 * player. The global rooms table is guarded by rooms_table_lock (first in
 * the lock order).
 *
 * The ticker thread (one per active room) advances gravity at tick_hz
 * under room->mutex, then broadcasts STATE by enqueueing onto each
 * player's send queue (client->queue_lock) - it never touches sockets.
 * On a clear of >= 2 lines it emits a garbage_event via garbage.h.
 *
 * Pure game rules live in libtetrisbrain; this module owns no sockets and
 * performs no I/O other than the garbage pipe write and log() calls.
 */

void room_init(void);

#endif /* TETRISD_ROOM_H */
