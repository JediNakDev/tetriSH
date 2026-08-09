# Requirements fixes

## tetrisd

- Added `SIGHUP` config reload with safe TCP listener rebinding.
- Added `SIGUSR1` room and player state dumps to `tetrislogd`.
- Made failed client writes terminate and clean up the session.
- Confirmed multiplayer room broadcasts and documented the server process model.
