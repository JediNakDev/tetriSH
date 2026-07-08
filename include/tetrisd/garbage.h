#ifndef TETRISD_GARBAGE_H
#define TETRISD_GARBAGE_H

/*
 * garbage.h - battle royale cross-room garbage transfer.
 *
 * A single pipe() pair plus one garbage-router thread. Room tickers write
 * a fixed-size garbage_event (<= PIPE_BUF, so the write is atomic) to the
 * pipe; the router thread reads events, picks a target room in a
 * different room, and injects garbage rows under that room's mutex
 * (rooms_table_lock -> room->mutex).
 *
 * This is the required "real IPC" boundary: the source room's ticker never
 * touches another room's state directly, so no thread ever holds two room
 * mutexes.
 */

void garbage_init(void);

#endif /* TETRISD_GARBAGE_H */
