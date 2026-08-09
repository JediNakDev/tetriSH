# Function-level logging policy

Every in-scope operation emits a start record and one completion record.
The completion record contains the final status or another stable outcome code.
A failed completion replaces the normal success completion instead of adding a second record.
Major functions also emit a direct domain record with the safe context already available at that boundary.
These records describe the operator-visible action, such as a daemon start, control command, authentication attempt, room transition, or session event, rather than repeating only the function name.

| Responsibility | Successful level | Examples |
|---|---:|---|
| Major user-visible workflow or subsystem operation | `LOG_INFO` | CLI command, control exchange, authentication, room lifecycle, session lifecycle |
| Minor meaningful operation used by a major workflow | `LOG_INFO` | transport frame, response construction, database exchange, server push |
| Helper, adapter, formatter, lookup, or parser | `LOG_DEBUG` | path lookup, JSON field extraction, small wrappers |
| Gameplay action or mechanic, regardless of size | `LOG_DEBUG` | movement, rotation, drop, hold, gravity, collision, scoring, garbage |
| Successful HTTTP request or server push boundary | `LOG_INFO` | received command, delivered state or result |
| Client refusal or HTTTP-equivalent 4xx outcome | `LOG_WARN` | malformed input, conflict, authorization failure, missing target |
| Server, dependency, IPC, configuration, or HTTTP-equivalent 5xx failure | `LOG_ERROR` | unavailable database, serialization failure, invalid secret, `501` reload |

The boundary that owns the final outcome logs its warning or error.
Lower layers preserve and return structured failure information without repeating the same failure record.
A lower layer logs separately only for an independent invariant violation, a locally handled failure, or diagnostic context that cannot be propagated.

Milestones inside a major function use `LOG_DEBUG` when they explain implementation progress, retries, or hand-offs.
A milestone uses `LOG_INFO` only when it is itself an operator-visible lifecycle or domain transition that should remain in the normal operational timeline.

Completion records preserve scalar return values as their raw status.
Pointer-returning functions use status `0` for a non-null result and `-1` for `NULL` without logging the pointer value.
Value-object returns use status `0` and do not serialize object contents.
A lower-layer `-1` remains at that function's classified INFO or DEBUG level; the owning boundary emits the single WARN or ERROR for the final outcome.

Logging is best effort and nonblocking.
Code ignores `log_send()` failures and must not change its primary result because logging is unavailable or saturated.

Safe context includes operation, method, status, room ID, player ID, session PID, phase, score, lines, elapsed time, and stable reason codes.
Logs must exclude passwords, credential bodies, JWTs, signing secrets, private keys, symmetric keys, decrypted frames, digests, and salts.
If no existing textual representation exists, log the truthful raw enum or integer rather than adding a translation API.

Normal deployments should configure `tetrislogd` above `LOG_DEBUG`.
Debug logging remains available for diagnostic runs without filling normal logs with 20 Hz gameplay mechanics.
