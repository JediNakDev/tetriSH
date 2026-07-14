/*
 * action.c - moving and rotating the active piece.
 *
 * Pure transforms build a candidate; the try_* handlers validate it against
 * the board before committing. No input mapping, no I/O.
 *
 * Author: Phatsakorn Ukanchanakitti
 */

#include "libtetrisbrain/action.h"
#include "libtetrisbrain/board.h"   /* board_collides, board_lock, board_clear_lines */
#include "libtetrisbrain/piece.h"   /* PIECE_ROTS */
#include "libtetrisbrain/rng.h"     /* rng_piece */
#include "libtetrisbrain/scoring.h" /* scoring_add */

/* ---- pure transforms ---- */

Piece action_rotate(Piece p, int step) {
    p.rot = ((p.rot + step) % PIECE_ROTS + PIECE_ROTS) % PIECE_ROTS;
    return p;
}

Piece action_move(Piece p, int dx, int dy) {
    p.x += dx;
    p.y += dy;
    return p;
}

/* ---- check-and-commit handlers ---- */

bool action_try_move(GameState *g, int dx, int dy) {
    Piece cand = action_move(g->active, dx, dy);
    if (board_collides(g, cand)) return false;
    g->active = cand;
    return true;
}

bool action_try_rotate(GameState *g, int dir) {
    Piece cand = action_rotate(g->active, dir);
    int n=piece_size(cand);
    if (!board_collides(g, cand)) goto able;
    for(int i=1;i<=n;i++)
    {
        //try moving right first
        cand=action_rotate(g->active, dir);
        cand=action_move(cand,i,0);
        if (!board_collides(g, cand)) goto able;

        //then try moving left
        cand=action_rotate(g->active, dir);
        cand=action_move(cand,-i,0);
        if (!board_collides(g, cand)) goto able;
    }
    goto unable;
    able:
        g->active = cand;
        return true;
    unable:
        return false;
}

bool action_lmove(GameState *g)    { return action_try_move(g, -1, 0); }
bool action_rmove(GameState *g)    { return action_try_move(g, +1, 0); }
bool action_rrot(GameState *g)     { return action_try_rotate(g, +1); }
bool action_lrot(GameState *g)     { return action_try_rotate(g, -1); }

/* After the active piece locks into the board: clear full rows, score them,
 * re-enable hold, and spawn the next piece (top out -> game over). */
static void post_lock(GameState *g) {
    int n = board_clear_lines(g);
    scoring_add(g, n);
    g->hold_used = false;
    if (!spawn_next(g))
        g->game_over = true;
}

bool action_softdrop(GameState *g) {
    bool result = action_try_move(g, 0, +1);
    if (!result) {
        board_lock(g, g->active);
        post_lock(g);          /* finish the lock cycle */
    }
    g->tick_count = 0;
    return result;
}
int action_harddrop(GameState *g) {
    int dropped = 0;
    while (action_softdrop(g)) dropped++;
    /* softdrop locks the piece once it can no longer fall. */
    return dropped;
}

bool spawn_next(GameState *g) {
    int len = (int)(sizeof g->next / sizeof g->next[0]);
    PieceKind k = g->next[0];

    /* shift the queue down one slot */
    for (int i = 0; i + 1 < len; i++)
        g->next[i] = g->next[i + 1];
    /* refill the freed tail with the next piece in the deterministic stream */
    g->next[len - 1] = rng_piece(g->seed, g->piece_generated_counter++);

    return board_spawn_piece(g, k);   /* false -> board topped out (game over) */
}

bool action_hold(GameState *g)
{
    if (g->hold_used)
        return false;                    /* only one hold per piece */

    PieceKind cur = g->active.kind;
    if (g->hold == PIECE_NONE) {
        g->hold = cur;
        spawn_next(g);                   /* nothing held yet: pull next from queue */
    } else {
        PieceKind held = g->hold;
        g->hold = cur;
        board_spawn_piece(g, held);      /* held piece becomes active */
    }
    return true;
}