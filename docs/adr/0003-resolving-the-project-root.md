# ADR 0003: do not add a shared project-root resolver

Status: rejected before full implementation.

Context: [issue #60](https://github.com/JediNakDev/tetriSH/issues/60).

## Decision

tetriSH does not provide a project-root module in libcommon.

The supported launcher is `dspawn2`, which preserves the working directory.
The auth path uses its working directory directly.
It reads `.tetrishrc` there, loads the JWT secret from `./auth/jwt_secret`, and uses relative database-socket paths as written.

Tests may `chdir()` to an isolated fixture directory.
This keeps tests away from the checkout's real `.tetrishrc` and `auth/jwt_secret` without adding a production binary or shared library API solely for testing.

`rc_load()` still returns the number of directives applied or `-1` when the file cannot be opened.
That distinction is required so the auth path can reject a missing configuration file instead of silently using every default.

## Consequences

The runtime relies on the supported launch convention rather than validating that the working directory is a tetriSH checkout.
A wrong working directory fails later when the requested file or socket cannot be opened.
No `root.c`, `root.h`, or shared root-resolution API exists.
