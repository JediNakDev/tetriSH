#ifndef LIBTETRISUTIL_HISTORYVIEW_H
#define LIBTETRISUTIL_HISTORYVIEW_H

/**
 * @file historyview.h
 * @brief The `history` table, as it travels to the player who asked for it.
 *
 * Plain-old-data only, matching gamestate.h and sessionstate.h: both ends of
 * UPD_HISTORY compile this struct and must agree on its layout exactly.
 * Lives in libtetrisutil, not beside the schema in tetrisd/history.h, so
 * bin/tetrisu can compile it without linking libtetrisdb - the client asks
 * for its history over HTTTP like everything else and never opens a
 * database connection itself.
 */

#include <stdint.h>

/** How many past rounds ride in one PlayerHistory. Not configurable: five is
 * a constant, matching the spec, not an rc key. */
#define HISTORY_VIEW_ROUNDS 5

/** Why a PlayerHistory does or does not carry rounds. */
typedef enum
{
    HISTORY_VIEW_OK = 0,     /**< At least one round; recent/best fields are valid. */
    HISTORY_VIEW_EMPTY,      /**< An account with no finished rounds yet. */
    HISTORY_VIEW_GUEST,      /**< Guest; history is kept per account. */
    HISTORY_VIEW_UNAVAILABLE /**< The database could not answer in time. */
} HistoryViewStatus;

/**
 * One finished round.
 *
 * ts_start/ts_end are 32-bit here because the `history` table's own columns
 * are SimpleDB ints (history.h documents their 2038 wrap) - widening them on
 * the wire would claim a precision the storage does not actually have.
 */
typedef struct
{
    int32_t score;
    int32_t lines;
    int32_t ts_start;
    int32_t ts_end;
} HistoryRound;

/** UPD_HISTORY's body: the asking player's own rounds and lifetime figures. */
typedef struct
{
    HistoryViewStatus status;
    HistoryRound recent[HISTORY_VIEW_ROUNDS]; /**< Newest first. */
    int recent_count; /**< Valid entries in recent[]; 0 unless status == OK. */
    int32_t best_score;
    int32_t best_lines;
    int32_t games_played;
} PlayerHistory;

/**
 * Seconds a round lasted, clamped to never negative.
 *
 * Shared by every renderer of a round's start/end - bin/tetrisu's
 * screen_history() and bin/tetrisctl's dashboard both compute this from a
 * round they read (a HistoryRound here or a tetrisd/history.h HistoryRow),
 * so it takes plain integers rather than either struct. Clock skew or a
 * malformed row is the only way ts_end could precede ts_start; printing a
 * negative survival time would be a worse answer than zero.
 */
static inline long history_survived_secs(long long ts_start, long long ts_end)
{
    long long d = ts_end - ts_start;
    return d < 0 ? 0 : (long)d;
}

#endif /* LIBTETRISUTIL_HISTORYVIEW_H */
