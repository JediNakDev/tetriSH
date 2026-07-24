#ifndef LIBCOMMON_SESSIONSTATE_H
#define LIBCOMMON_SESSIONSTATE_H

#include <stdbool.h>

/* Where a client is in its lifecycle. */
typedef enum {
    SESSION_NONE = 0,      /* no session yet                       */
    SESSION_IDLE,     /* handshake done, not in a room        */
    SESSION_WAITING,       /* in a room, waiting for game start    */
    SESSION_PLAYING,       /* game running                         */
    SESSION_GAME_OVER,     /* topped out, still in the room        */
    SESSION_DISCONNECTED
} SessionPhase;

#define ROOM_NONE -1

typedef struct {
    SessionPhase phase;
    int  room_id;          /* ROOM_NONE when not in a room */
    int  player_id;        /* unique within the room       */
    bool is_owner;         /* may start the game / kick    */
} SessionState;

#endif