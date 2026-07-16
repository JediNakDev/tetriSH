#ifndef LIBCOMMON_GAMESTATE_H
#define LIBCOMMON_GAMESTATE_H

/*
 * gamestate.h - the shared tetriSH data model.
 *
 * Plain-old-data only: no logic, no I/O, no link dependency. Lives in
 * libcommon because every component needs these types - libtetrisbrain owns
 * the rules, but tetrisd serialises the state and tetrisu renders it, and all
 * of them must agree on the exact layout.
 *
 * Author: Phatsakorn Ukanchanakitti
 */

#include <stdbool.h>

/* Playfield dimensions. Classic Tetris guideline.
 * The array is taller than the visible field: the top BOARD_BUFFER_HEIGHT
 * row are a spawn zone where pieces appear before falling into the main
 * field. Rendering of that zone (hidden, dimmed, marked) is the caller's
 * choice; the engine treats all BOARD_HEIGHT rows as playable. */
#define BOARD_WIDTH          10
#define BOARD_MAIN_HEIGHT    20   /* main playfield rows */
#define BOARD_BUFFER_HEIGHT  6    /* spawn rows on top */
#define BOARD_HEIGHT (BOARD_MAIN_HEIGHT + BOARD_BUFFER_HEIGHT)

/* The seven one-sided tetrominoes, plus an empty sentinel. */
typedef enum {
    PIECE_NONE = 0,
    PIECE_I,
    PIECE_O,
    PIECE_T,
    PIECE_S,
    PIECE_Z,
    PIECE_J,
    PIECE_L,
    PIECE_COUNT      /* number of real pieces + 1 (for NONE) */
} PieceKind;

/* One board cell: PIECE_NONE = empty, else the kind that locked here. */
typedef int Cell;

/* A live piece: kind, rotation index 0..3, and top-left origin (x,y). */
typedef struct {
    PieceKind kind;
    int   rot;   /* rotation state 0..3 */
    int   x;     /* column of piece origin (may be negative) */
    int   y;     /* row of piece origin (may be negative at spawn) */
    //x and y are coordinate of the top left of the frame of the piece.
} Piece;

/* Player inputs the engine understands. */
typedef enum {
    MOVE_NONE = 0,
    MOVE_LEFT,
    MOVE_RIGHT,
    MOVE_ROT_LEFT,
    MOVE_ROT_RIGHT,
    MOVE_SOFT_DROP,
    MOVE_HARD_DROP,
    HOLD,
    //,PAUSE //if we want
} Move;

/* Full authoritative game state. Passed by pointer to every engine call. */
typedef struct {
    Cell   board[BOARD_HEIGHT][BOARD_WIDTH];
    Piece  active;        /* currently falling piece */

    PieceKind next[5];       /* next piece to spawn */

    PieceKind hold;       /* piece in hold */
    bool hold_used;   /* true for already used hold. reset when a piece is locked */

    int score;
    int lines;       /* total lines cleared */
    int level;       /* drives gravity speed */

    int tick_count; /* accumulated ticks toward next gravity step */
    int tick_trigger;    /* accumulated ticks the piece has rested */

    unsigned seed;
    unsigned piece_generated_counter;

    bool   game_over;
} GameState;

#endif /* LIBCOMMON_GAMESTATE_H */
