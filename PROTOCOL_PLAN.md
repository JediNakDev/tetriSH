# Protocol layer plan — `libhtttp` and `libtetrissh`

Implementation plan for the two protocol libraries, covering every open item in
[TODO.md](TODO.md) §7 (`libtetrissh`), §8 (`libhtttp`), plus §18 (table-driven
dispatcher) and §19 (replay protection), which live in those libraries even
though the TODO files them elsewhere.

Written 2026-08-09 from a read of the current tree. Line references are to that
state; re-check them if the files have moved on.

---

## State of play

Both libraries are in better shape than the checklist suggested. Several §7/§8
boxes were already satisfied in code and have since been ticked in TODO.md. What
follows is only the work that genuinely remains.

Two corrections worth carrying into the work:

**The client-to-server request path does not exist.** `src/tetrisu/net.c:31`
defines `CMD_PATH "/"` and `send_cmd` uses it for every method (`:134`).
`session_dispatch` (`src/tetrisd/session.c:136`) branches on method alone and
never reads `req->path`. The `/game/move`-style paths appear only in the header
comment (`include/libhtttp/htttp.h:26-29`), `htttp.md`, and the tests. Only
server-to-client pushes carry real paths (`/game/state`, `/game/result`). So
§8's path conformance item is a build, not a rename.

**`libhtttp` itself is close to finished.** The parser is app-agnostic,
zero-copy, bounds-checked and injection-guarded, with `Content-Length`
cross-checked in both directions (`src/libhtttp/htttp.c:177-198`). Nearly all
remaining §8 work is in the *callers* — `tetrisd/session.c` and `tetrisu/net.c` —
not in `htttp.c`.

---

## `libhtttp`

### H1 — Table-driven dispatcher (§18)

Do this **before** H2. It turns the wire-format change from control-flow surgery
into data edits, and the fallthrough gives two required status codes for free.

Replace the `strcmp` ladder in `session_dispatch` (`src/tetrisd/session.c:136`)
with a route table:

```c
typedef struct {
    const char *method;
    const char *path_fmt;    /* "/room/%d/player/%d", "/room/%d", ... */
    int         min_phase;   /* SESSION_PLAYING, etc. */
    int       (*fn)(Session *, const htttp_request_t *, int room, int player);
} route_t;
```

One row per method, one match loop. Adding a method becomes a one-line change,
which is the phrasing the handout uses ("a strategic choice").

Fallthrough behaviour, which the current ladder cannot express:

- method not in the table → `501 Not Implemented`
- method in the table but wrong phase → `409 Conflict`

`htttp_reason` already carries both phrases (`src/libhtttp/htttp.c:585-606`).

### H2 — Wire format conformance (§8)

One atomic change. It breaks client and server simultaneously and touches the
tests, so it lands whole, on a branch.

Target table, fixed by the handout:

```
JOIN | LEAVE | START    /room/<id>
MOVE | ROTATE | DROP    /room/<id>/player/<pid>
STATE                   /room/<id>
```

Steps:

1. **Client sends real paths.** Remove `CMD_PATH` (`src/tetrisu/net.c:31`); give
   `send_cmd` a path argument. The client already tracks room and player in
   `c->session`, so it can build `/room/%d/player/%d`.

2. **Server reads the path.** In the H1 route table, parse the path per row.
   The `sscanf(path, "/room/%d/player/%d", &room, &player)` pattern already
   exists at `src/tetrisctl/control_plane.c:310` — lift it into a shared helper
   rather than writing a second copy.

3. **Validate the path against the session.** This is the security half and the
   main reason the change is worth making: a request for
   `/room/5/player/9` arriving on the socket that owns player 3 is a `403`, not
   a move. Never trust the path's identity claim.

4. **`UPD_GAME /game/state` → `STATE /room/<id>`.** Send site
   `src/tetrisd/session.c:354`, receive site `src/tetrisu/net.c:319`.

5. **Body encoding.** Currently a raw byte `0x00`/`0x01`. Handout requires text:
   `MOVE` → `LEFT`/`RIGHT`, `ROTATE` → `CW`/`CCW`, `DROP` → `SOFT`/`HARD`. This
   removes `body_byte()` (`src/tetrisd/session.c:125`) in favour of a token
   compare. `JOIN`'s room id stays numeric but becomes ASCII digits.

   Note the existing hazard the comment at `src/tetrisu/net.c:146` warns about:
   the byte `0x01` and the character `'1'` are not the same value on the wire.
   Moving to tokens removes that trap for good.

6. **`Content-Type`.** `application/tetris-command` on client requests carrying
   a body; `application/tetris-state` on server state pushes. One
   `htttp_header_set` call at each of the two send sites. Only
   `application/json` appears in the tree today
   (`src/tetrisctl/control_plane.c:160`), and that one is the control plane —
   leave it alone.

7. **Documentation follows the code.** `include/libhtttp/htttp.h:26-29` and
   `include/libhtttp/htttp.md` both describe the old table.

8. **Tests.** Roundtrip table `tests/test_htttp.c:97-104`; also
   `tests/test_auth.c:600` and `:814` use the old paths.

### H3 — Unreachable status codes (§8)

The game path currently sends no responses at all — see the comment at
`src/tetrisd/session.c:189`, "Error responses are out of scope per htttp.md".
That single decision is why five codes are unreachable. H1's route table is the
natural home for all of them.

| Code | Site |
|------|------|
| `201` | `JOIN` with room id 0 that creates a room. The `ADMIN_JOIN` reply already distinguishes create from join. |
| `401` | Already reachable — `src/libtetrisauth/tauth.c:189`, `:282`. |
| `403` | Path player id ≠ session player id (from H2 step 3). |
| `413` | `session_recv` returns `SESSION_ERR_TOOBIG`; reply before closing. |
| `429` | Per-session move rate limit. |

Two caveats:

- **`413` is best-effort.** On recv, an oversize frame leaves the stream out of
  sync and `libtetrissh` marks the session dead
  (`include/libtetrissh/tetrissh.h`, `SESSION_ERR_TOOBIG`). Send the `413`, then
  close the fd. Do not attempt to keep reading.
- **`429` wants a counter**, which §S2 below adds anyway for replay protection.
  Sequence the two so the counter is built once.

### H4 — Tests and documentation (§8)

- Add the one missing malformed case to `test_malformed_request`
  (`tests/test_htttp.c:399`): **a header value containing a colon**. The other
  five named cases already exist — see the TODO.md entry for the line numbers.
- README: the parse/serialise design choice (one-shot, zero-copy, caller-owned
  buffer) and the `htttp_err_t` → status-code mapping. The rationale is already
  written as comments in `src/libhtttp/htttp.c`; lift it, do not re-derive it.

---

## `libtetrissh`

### S1 — Cleanup audit (§7) — **DONE 2026-08-09**

Confirmation exercise, not a code change. The deliverable is the evidence.
Result: **no leak on any half-failed handshake path.** Findings below are the
Q&A answer, ready to say out loud.

#### Static walk

| Function | `goto fail` sites | Early returns bypassing `fail:` | OpenSSL handles owned |
|---|---|---|---|
| `session_connect` (`tetrissh.c:53`) | 13 | 1 — `RAND_bytes` (`:69`) | `X509 *server_cert`, `EVP_PKEY *server_pub` |
| `session_accept` (`tetrissh.c:188`) | 15 | 0 | none |

Both are single-exit. The `fail:` block in `session_connect`
(`tetrissh.c:169-181`) frees both handles; every one of the 13 jumps reaches it.

Three points worth being able to defend:

- **`server_pub = X509_get_pubkey(server_cert)` (`:142`) returns a NEW
  reference.** It is not a borrow of the cert's internal key, so the
  `EVP_PKEY_free` at `:180` is both required and correct. Omitting it would leak
  an `EVP_PKEY` on every successful handshake, not just the failing ones.
- **The `RAND_bytes` early return (`:69`) is the only path that skips `fail:`,
  and it is safe:** every pointer is still `NULL` and nothing is allocated. It
  also skips `OPENSSL_cleanse(session_key)`, which is fine — `session_key` is
  untouched stack at that point, filled later by `generate_session_key` (`:147`).
- **`session_accept` owns no `X509*`/`EVP_PKEY*` at all.** It ships the
  certificate as raw bytes (`fread` into `cert_data`), and `priv` is
  caller-owned — freeing it there would be a double-free.

`common.c` helpers audited read-only (it may not be modified). All are
single-exit and correct: `verify_message_pss` frees its own `X509_get_pubkey`
result on all four exits including the two early returns; `verify_server_cert`
frees `ca_cert`, the `X509_STORE` and the `X509_STORE_CTX` on every path;
`rsa_encrypt_block`/`rsa_decrypt_block`/`sign_message_pss` free their
`EVP_PKEY_CTX`/`EVP_MD_CTX`. `EVP_PKEY_CTX_new` does not take ownership of the
key, so no double-free.

#### Dynamic proof

`valgrind` does not exist for macOS/arm64. Used Apple's `leaks` with
`MallocStackLogging=1` instead.

Harness: `scratchpad/leakcheck.c` (not in the repo — see below). It exists
because `tests/test_session.c` runs `session_accept` in forked children that
`_exit()`, which no leak checker can see. The harness runs every failing
handshake **in one process**, 100 iterations each, 800 handshakes total.

The eight paths driven, and why each was chosen:

| Path | Outcome | State at `fail:` |
|---|---|---|
| Client, CA does not vouch for cert | `ERR_AUTH` | `server_cert` live, `server_pub` NULL |
| **Client, peer gone at final send** | `ERR_IO` | **both handles live — the case the requirement names** |
| Client, truncated cert body | `ERR_AUTH` | `server_cert_buf` live, `server_cert` NULL |
| Client, peer dies before signing | `ERR_IO` | early heap only |
| Client, peer dies after sig, before cert | `ERR_IO` | sig buffers live |
| Server, length announced then vanish | `ERR_IO` | partial buffers |
| Server, hostile length (2^30) | `ERR_PROTO` | refused before `malloc` |
| Server, instant EOF | `ERR_IO` | nothing allocated |

The second row is the one that matters: cert verified, signature verified,
`X509_get_pubkey` called, *then* the send fails — the only path where `fail:`
has two OpenSSL handles to release.

```
Process 95680: 7473 nodes malloced for 646 KB
Process 95680: 0 leaks for 0 total leaked bytes.
Physical footprint: 3952K   (flat across all 800 handshakes)
```

**Negative control**, because a checker reporting zero proves nothing until it
has been shown to report non-zero. Same harness, one deliberately unfreed
`load_cert_bytes` result per iteration, 20 iterations:

```
Process 96793: 1387 leaks for 97888 total leaked bytes.
  8   leakcheck_ctl   0x1027756d0 load_cert_bytes + 64
```

It catches exactly the class of leak this audit is about, and attributes it to
the right frame. The clean run above is therefore meaningful.

#### Follow-ups this turned up

- The harness covers three paths `tests/test_session.c` does not (two-handle
  failure, truncated cert, post-signature hangup) and runs `session_accept`
  in-process. Worth landing as a permanent test; currently scratchpad only.
- `verify_server_cert` in `common.c` writes the certificate validity window to
  **stdout** with `printf` on every handshake — visible in the harness output. A
  library should not own stdout. `common.c` may not be modified, so this is a
  "know and mention", not a fix.

### S2 — Replay protection (§19)

A real design gap, and an explicitly named Q&A question: *a MITM replays an
earlier `MOVE` frame — what stops it?* Today, nothing.

Cheapest fix that survives the question:

1. Add `uint64_t send_seq, recv_seq` to `session_t`
   (`include/libtetrissh/tetrissh.h`). Both zeroed at handshake, so every
   session starts fresh.
2. `session_send`: prepend the counter to the plaintext before encrypting.
3. `session_recv`: after decrypt, require `seq == ++s->recv_seq`. On mismatch,
   return `SESSION_ERR_PROTO` and mark the session dead.

Costs 8 bytes per frame. No new crypto, no key-schedule change, no `common.c`
edit.

**Check before committing to this shape:** the counter is only tamper-proof if
`common.c` authenticates the whole plaintext under its HMAC. `common.c` is
unmodifiable per §7, so if it does not, the counter has to move to a position
that *is* covered, and the design changes. Confirm first — this determines
whether S2 is an afternoon or a redesign.

Sequence S2 **after** H2 so the wire format breaks exactly once.

### S3 — Documentation (§7)

`include/libtetrissh/tetrissh.h` already documents the part that matters and is
easy to get wrong: which errors leave the session usable (`SESSION_ERR_NOSPACE`
— frame discarded, session fine) versus dead (`SESSION_ERR_TOOBIG` on recv —
stream out of sync, close the fd). Lift that into the README.

Add one paragraph on the ownership contract, which is the thing that trips
callers: the library never opens or closes the fd. `connect()`, `accept()` and
`close()` are all the application's job, and `session_close` zeroes key material
without touching the descriptor.

---

## Order

| # | Work | Why here |
|---|------|----------|
| 1 | **S1** cleanup audit | Independent, cheap, closes a graded item and rehearses a Q&A answer |
| 2 | **H1** table-driven dispatcher | Makes H2 data edits instead of surgery; unlocks `501`/`409` |
| 3 | **H2** wire format | The big one. Atomic across client, server and tests |
| 4 | **H3** status codes | Drop into the table H1 built |
| 5 | **S2** replay counter | After H2, so the wire breaks once. Gate on the `common.c` HMAC check |
| 6 | **H4 / S3** docs and last test | Lift from existing code comments |

## Risk

**H2 is the one to be careful with.** It breaks client and server at the same
moment and touches `tests/test_auth.c`, so a half-landed H2 leaves nothing
runnable — which is fatal for §16, the baseline MVP walkthrough, since that is
the pass/fail gate. Branch it, land it whole, and re-run the walkthrough
immediately after.

Everything else is independently landable.
