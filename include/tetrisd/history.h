#ifndef TETRISD_HISTORY_H
#define TETRISD_HISTORY_H

/**
 * @file history.h
 * @brief One finished round, recorded in the `history` table.
 *
 * Two consumers, which is why the schema text is here rather than in either
 * of them: src/tetrisd/session.c calls history_report(), and bin/tetrisdb
 * provisions the table and the semaphore before any session exists.
 *
 * THE SCHEMA TEXT LIVES BESIDE ITS ONLY PARSER, following
 * libtetrisauth/provision.h. tdb_row_fields() hands out fields POSITIONALLY,
 * so a column reordered in one file while the indices live in another would
 * misread with no error anywhere. Keeping both here makes that a single-file
 * fact.
 *
 * HAZARDS THAT BELONG WITH THE SCHEMA, because this is where the next writer
 * of `history` will look:
 *
 *   - ANYTHING ELSE THAT EVER WRITES THIS TABLE MUST TAKE HISTORY_SEM_NAME.
 *     Uniqueness of id is a convention, not a property of the data: SimpleDB
 *     appends an unlocked page when every existing page is full, so two
 *     concurrent inserts can both commit with no deadlock and no error. The
 *     transaction inside history.c is a second layer, not the guard. The full
 *     argument is in libtetrisauth/provision.h, which owns the same hazard for
 *     `user`.
 *   - ts_start and ts_end are SimpleDB's int, which is a Java int, so they are
 *     32-bit and these Unix-seconds values WRAP IN 2038. history_report()
 *     takes them as long long because that is what time(NULL) gives and
 *     narrowing at the boundary would hide the cliff; the column is where it
 *     actually is.
 *   - id is allocated max(id)+1, so it RECYCLES if the highest-numbered row is
 *     ever deleted. Nothing deletes rows today, and SimpleDB has no UPDATE.
 *   - user_name is stored quoted by tdb_quote(), whose doubling of an inner
 *     quote survives into storage: a stored name can read back with '' where
 *     one quote went in.
 */

/** The catalog line bin/tetrisdb start creates before spawning the JVM. */
#define HISTORY_DB_TABLE "history"
#define HISTORY_DB_SCHEMA                                                      \
    "id int, player_id int, user_name string, score int, lines int, "          \
    "ts_start int, ts_end int"

/** Serializes the id allocation and the insert across session processes.
 * Recreated by bin/tetrisdb start, so a session killed while holding it cannot
 * wedge every later game. */
#define HISTORY_SEM_NAME "/tetrish_history"

/**
 * Records one finished round.
 *
 * Called once from session.c's game-over branch, which is the only caller.
 *
 * BEST EFFORT, AND IT NEVER REPORTS. Every failure is one log line and a
 * return, because nothing above this can act on one: the player's board is
 * already finished and the round's outcome does not depend on the row. It
 * blocks for at most SEM_WAIT_MS plus the db_timeout rc key's value, spent
 * inside session_main()'s poll loop.
 *
 * @param player_id  SessionState.player_id. Room-scoped and assigned in join
 *                   order, NOT a persistent account id: it identifies a seat
 *                   in one room, and the same number names a different person
 *                   in another room or after a rejoin.
 * @param user_name  Display name as tauth_name() gave it at JOIN; "" for a
 *                   guest, which stores as an empty string rather than a NULL
 *                   SimpleDB has no way to express.
 * @param score      Final GameState.score.
 * @param lines      Final GameState.lines, the lines-cleared count.
 * @param ts_start   Wall-clock seconds when the round started.
 * @param ts_end     Wall-clock seconds when the top-out was detected. Their
 *                   difference is the survival time; both are stored rather
 *                   than the difference so a later reader can sort by either.
 */
void history_report(int player_id, const char *user_name, int score, int lines,
                    long long ts_start, long long ts_end);

#endif /* TETRISD_HISTORY_H */
