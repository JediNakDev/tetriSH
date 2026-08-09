# Requirements fixes

## tetrisd

- Added `SIGHUP` config reload with safe TCP listener rebinding.
- Added `SIGUSR1` room and player state dumps to `tetrislogd`.
- Made failed client writes terminate and clean up the session.
- Confirmed multiplayer room broadcasts and documented the server process model.

## libtetrisbrain

- Added a 500 ms lock delay that resets after movement or rotation.
- Kept hard drop immediate and soft drop delay-aware.
- Removed engine logging so the library is pure.
- Documented rotation, scoring, gravity, and locking rules.

## tetrisctl

- Added an end-to-end test with 64 flooded TCP connections.
- Confirmed `tetrisctl shutdown` still works through local IPC.
- Documented all extra commands and the control wire format.

## tetrisu

- Added clean `SIGINT` cancellation with terminal restoration.
- Added pseudo-terminal tests for both `q` and `SIGINT` exits.
- Documented rendering and all key bindings.
