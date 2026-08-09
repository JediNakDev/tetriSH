#ifndef TETRISD_HISTORY_H
#define TETRISD_HISTORY_H

#include <stdbool.h>

#include "libhtttp/htttp.h"
#include "libtetrisutil/historyview.h"
#include "libtetrisutil/limits.h" /* MAX_PLAYER_NAME */
#include "libtetrisutil/sessionstate.h" /* SessionPhase */
#include "libtetrissh/tetrissh.h" /* session_t */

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

/*
 * --- reading the table back -----------------------------------------------
 *
 * Two consumers: bin/session (one player's own history, over HTTTP) and
 * bin/tetrisctl (the server-wide view, queried in-process). Both link
 * src/tetrisd/history.c directly rather than going through tetrisd's admin
 * thread - see the spec (issue #79) for why routing this through the control
 * plane was rejected.
 *
 * Every statement here is a plain, unbounded `select`: no id-walking, no
 * pagination. SimpleDB has no LIMIT, so the caller reads the whole matching
 * set and keeps only the rows it needs. A reply too large for its buffer is
 * reported as unavailable, exactly as tdb_row_count() already treats any
 * oversized reply - not as a wrong or truncated answer.
 *
 * These take no semaphore and open no transaction. HISTORY_SEM_NAME
 * serializes id allocation between WRITERS; a reader that took it could let a
 * stalled caller delay a player's game-over row.
 */

/** One row read back from `history`, server-wide. Not the wire struct
 * (libtetrisutil/historyview.h carries one player's own view) - this one
 * names the account, which only the in-process tetrisctl reader needs.
 *
 * A guest's rows carry user_name == "" (history_report()'s own contract);
 * grouping or matching on that empty string aggregates every guest's rounds
 * together. Callers matching a live player's roster name never see it,
 * because a connected guest's displayed name is server-assigned ("Player N",
 * room.c), never empty. */
typedef struct
{
    char user_name[MAX_PLAYER_NAME];
    int score;
    int lines;
    long long ts_start;
    long long ts_end;
} HistoryRow;

/** Suggested capacity for a history_read_best_scores() caller's array: enough
 * to cover any roster bin/tetrisctl will ever display at once. */
#define HISTORY_BEST_SCORES_MAX 256

/**
 * Reads one account's recent rounds and lifetime figures.
 *
 * Called from history_offer() with the asking player's own user_name, never
 * "" - a guest is answered without calling this (see history_offer()).
 *
 * @param user_name  As tauth_name() gives it. Must be non-empty.
 * @param out        Receives the result. *out is fully overwritten; `status`
 *                   is set on every path, including failure
 *                   (HISTORY_VIEW_UNAVAILABLE).
 */
void history_read_player(const char *user_name, PlayerHistory *out);

/**
 * Reads the most recently finished rounds, across every player, newest
 * first.
 *
 * @param out  Receives up to `max` rows.
 * @param max  Capacity of out.
 * @returns  Rows written (0..max), or -1 if the database could not answer.
 */
int history_read_recent(HistoryRow *out, int max);

/**
 * Reads every distinct account's all-time best score.
 *
 * Only `user_name` and `score` are meaningful in each row; `lines`,
 * `ts_start` and `ts_end` are always 0. If the table holds more distinct
 * names than `max`, the extra ones are silently absent from the result -
 * acceptable here because the only caller matches this against a roster of
 * currently connected players, not the other way around.
 *
 * @param out  Receives up to `max` rows.
 * @param max  Capacity of out.
 * @returns  Rows written (0..max), or -1 if the database could not answer.
 */
int history_read_best_scores(HistoryRow *out, int max);

/**
 * One dispatch arm: a HISTORY request.
 *
 * Called as a guard at the top of session_dispatch(), directly below the
 * existing tauth_offer() call and for the same reason: it owns its method
 * end to end and answers on the wire itself, so session.c does not need to
 * know HISTORY exists beyond this one call.
 *
 * Refuses with 409 while `phase == SESSION_PLAYING` - the read blocks inside
 * session_main()'s poll loop, and a live board must never be stalled by a
 * request the player could have made from the lobby. A guest (`user_name`
 * == "") is answered with HISTORY_VIEW_GUEST and touches the database not at
 * all, keeping a guest off it end to end (issue #52's Invariant A).
 *
 * @param req        The parsed request.
 * @param sh         Where to push UPD_HISTORY, or a bare 409, if this
 *                   consumes the request.
 * @param user_name  tauth_name()'s result for this connection; "" for a
 *                   guest.
 * @param phase      The session's current phase.
 * @returns true if it consumed the method (an answer was sent, or a send was
 *          attempted and failed), false if the request is none of its
 *          business.
 */
bool history_offer(const htttp_request_t *req, session_t *sh,
                   const char *user_name, SessionPhase phase);

#endif /* TETRISD_HISTORY_H */
