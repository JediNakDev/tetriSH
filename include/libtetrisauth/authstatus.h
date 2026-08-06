#ifndef LIBTETRISAUTH_AUTHSTATUS_H
#define LIBTETRISAUTH_AUTHSTATUS_H

/*
 * authstatus.h - the one predicate that both sides of the wire implement.
 *
 * A response counts toward auth_max_attempts if and only if it means the
 * credentials were wrong: 401 and 404. 400, 409 and 500 do not count, and
 * NOTHING RESETS THE COUNTER for the life of the connection.
 *
 * That sentence is the whole rule, and it is written to be short because it is
 * implemented TWICE - once in libtetrisauth, once in src/tetrisu/net.c - and a
 * rule that is easy to state is worth more here than a rule that is optimal.
 * A second copy of the status list anywhere is the exact failure this file
 * exists to prevent, so both sides consume this macro rather than writing
 * `401 || 404` again. tetrisu includes it and links no auth code; it is a
 * macro, so $(HEADERS) reaches every binary at no link cost.
 *
 * Why nothing resets it, which is the part that looks like an oversight:
 * "reset on any success" reads to a script as four wrong logins, one GUEST,
 * four more wrong logins, repeating forever on one connection. #48 decision 14
 * said "consecutive"; that word invites exactly this reading and was amended to
 * "cumulative per connection".
 *
 * That loop is now closed twice over, because #48 decision 3 was later
 * overturned and identity is fixed by the pre-auth exchange: a 200 of any kind
 * ends that exchange, and every credential offered afterwards is refused 409
 * without ever reaching this predicate. The rule is unchanged and still stated
 * as "cumulative", because it is the counter's meaning that matters to a
 * reader and not the fact that only one caller can now move it. The two
 * wordings describe identical observable behaviour either way.
 *
 * Why 400 does not count, reversing an earlier guess: the username allowlist
 * is known to tetrisu as well as to the server, so the client refuses a bad
 * name before it reaches the wire. A 400 from our own client is a bug in our
 * client, and disconnecting a user for a validation bug they cannot see is the
 * same act as disconnecting them for following the error message that told
 * them a name was taken.
 *
 * WHAT THE CAP IS AND IS NOT. The counter is per connection, and reconnecting
 * starts a fresh one, so this is not a brute-force defence in any meaningful
 * sense - an attacker willing to redo the libtetrissh handshake has an
 * unlimited budget whatever counts. The real defence against online guessing
 * is PBKDF2 at 600,000 iterations. What the cap does is stop a stuck client
 * and a lazy script from hammering one socket. Tuning its status set for
 * security is tuning the wrong control.
 *
 * THE SERVER TELLS THE CLIENT NOTHING. X-Auth-Attempts-Remaining was named and
 * deliberately not built: it would be the only place in the protocol carrying
 * a payload on a refusal, and it hands an attacker the exact cap for free. The
 * client mirrors the predicate and reports only failures it has counted
 * itself; it holds no copy of auth_max_attempts at all, so there is no number
 * for an operator's rc edit to make false.
 *
 * REGISTER is uncapped BY CONSTRUCTION rather than by an exemption clause:
 * everything it can return (200/400/409/500) is exempt, so no sentence in the
 * rule mentions REGISTER. The price is an unlimited username-existence oracle
 * per connection, and it is not bought back, because the username IS the
 * roster display name, it binds to nothing else, the information is useless
 * without a 65 ms-per-guess password, and REGISTER must answer 409 on a
 * duplicate so the surface cannot be closed anyway.
 *
 * Full reasoning: #56. The client's side is #57.
 *
 *
 * ---------------------------------------------------------------------------
 * UNRESOLVED, AND THE ONE PLACE A REVIEWER SHOULD PUSH BACK ON THIS SPEC.
 *
 * #56 handed the question "where does this macro live" to #55, and #55 NEVER
 * ANSWERED IT. Its checklist says tetrisauth.h carries three functions and
 * TAUTH_OK/TAUTH_DROP, and nothing else; #58 then confirmed that header "stays
 * exactly #55's three functions", and established the precedent that a second
 * consumer with a different job gets its own header rather than widening the
 * first.
 *
 * A third header applying that precedent to a third consumer is the smallest
 * choice consistent with both closed resolutions, so it is what this spec
 * ships. It is a derivation, not a decision anyone took. If the intent was for
 * libtetrisauth's public header to be "what anything in the tree may include",
 * fold this file into tetrisauth.h and delete it - nothing else in the design
 * moves either way.
 * ---------------------------------------------------------------------------
 */

/* Counts toward auth_max_attempts: the statuses that mean the credentials were
 * wrong. 400/409/500 mean nobody guessed anything - see #56. */
#define AUTH_STATUS_COUNTS(st)  ((st) == 401 || (st) == 404)

#endif /* LIBTETRISAUTH_AUTHSTATUS_H */
