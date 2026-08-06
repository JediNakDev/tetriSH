CC      := cc
# -Werror=unused-result, and only that one, is deliberate (#60 decision 2):
# rc_load() is warn_unused_result, so "a reader forgot to
# check whether the config file was found" is a build failure rather than a
# code review that has to happen every time. Targeted rather than blanket
# -Werror, so the existing -Wall -Wextra warnings stay warnings.
CFLAGS  := -Wall -Wextra -Werror=unused-result -O2 -Iinclude
LDFLAGS := -Llib
LDLIBS  := -ltetrisauth -ltetrissh -lhtttp -ltetrisbrain -ltetrisdb -lcommon -lssl -lcrypto -lpthread
OPENSSL := $(shell brew --prefix openssl)
CFLAGS  += -I$(OPENSSL)/include
LDFLAGS += -L$(OPENSSL)/lib

BIN_DIR := bin
LIB_DIR := lib

#
# Every header, as a prerequisite for everything that compiles.
#
# Without this, changing a struct in include/ rebuilds nothing: make only sees
# the .c files. That is not a slow build, it is a WRONG one - bin/session kept
# an old 16-byte SessionState while bin/tetrisd had the new 212-byte version,
# so the two halves of the server disagreed about the wire format and every
# UPD_SESSION was silently dropped by the client as the wrong length.
#
# Deliberately coarse: any header touches everything. At this size that costs a
# couple of seconds, and it cannot be wrong the way a hand-maintained list of
# per-target dependencies eventually is.
#
# src/ as well as include/: private helper headers that deliberately stay out
# of include/ - src/libtetrissh/common.h, src/libtetrisauth/jwt_helper/*.h -
# are headers like any other, and leaving them out reintroduces exactly the
# stale rebuild this list exists to prevent.
HEADERS := $(shell find include src -name '*.h' 2>/dev/null)

LIBS := $(LIB_DIR)/libtetrisauth.a $(LIB_DIR)/libtetrissh.a $(LIB_DIR)/libhtttp.a \
        $(LIB_DIR)/libtetrisbrain.a $(LIB_DIR)/libtetrisdb.a $(LIB_DIR)/libcommon.a \
        $(LIB_DIR)/libtetrisui.a

# tetrish system programs (sys, ...) compiled as standalone binaries, PA1-style.
TETRISH_LIB_SRCS := $(wildcard src/tetrish/lib/*.c)
SYSPROG_SRCS     := $(wildcard src/tetrish/system_programs/*.c)
SYSPROG_BINS     := $(SYSPROG_SRCS:src/tetrish/system_programs/%.c=$(BIN_DIR)/%)

BINS := tetrish $(BIN_DIR)/tetrisd $(BIN_DIR)/session $(BIN_DIR)/tetrislogd $(BIN_DIR)/tetrisctl $(BIN_DIR)/tetrisdb $(BIN_DIR)/tetrisu $(SYSPROG_BINS)

.PHONY: all clean dirs rc
all: dirs rc $(LIBS) $(BINS)

dirs:
	@mkdir -p $(BIN_DIR) $(LIB_DIR) var/log var/run

# sample.tetrishrc is the documented configuration surface and is tracked in
# git; .tetrishrc is gitignored, so a fresh clone has no config at all and
# every reader would refuse to start (#60 decision 3). Installed here rather
# than by weakening that refusal.
#
# NEVER OVERWRITES. An existing .tetrishrc is the operator's file.
rc:
	@[ -f .tetrishrc ] || { cp sample.tetrishrc .tetrishrc && \
	  echo "installed .tetrishrc from sample.tetrishrc"; }

# === Libraries ===
#
# Every one of these is a wildcard, which is what keeps the parallel Phase 4
# sessions off this file: jwt.c (#53), secret.c (#58) and tauth.c (#55) all
# land in src/libtetrisauth/ with no rule to add, as does libtetrisdb's
# tdb_socket_t (#44).
#
# A wildcard per directory, because % does not recurse: jwt_helper/ is one, and
# libtetrisdb splits its two contracts into pipe/ (a child process and a lossy
# queue) and socket/ (one connection under a deadline, and the launcher for the
# runner it talks to), with the files they share left at the top level.
LIBTETRISAUTH_SRCS  := $(wildcard src/libtetrisauth/*.c) \
                       $(wildcard src/libtetrisauth/jwt_helper/*.c)
LIBTETRISSH_SRCS    := $(wildcard src/libtetrissh/*.c)
LIBHTTTP_SRCS       := $(wildcard src/libhtttp/*.c)
LIBTETRISBRAIN_SRCS := $(wildcard src/libtetrisbrain/*.c)
LIBTETRISDB_SRCS    := $(wildcard src/libtetrisdb/*.c) \
                       $(wildcard src/libtetrisdb/pipe/*.c) \
                       $(wildcard src/libtetrisdb/socket/*.c)
LIBCOMMON_SRCS      := $(wildcard src/libcommon/*.c)
LIBTETRISUI_SRCS         := $(wildcard src/libtetrisui/*.c)

LIBTETRISAUTH_OBJS  := $(LIBTETRISAUTH_SRCS:.c=.o)
LIBTETRISSH_OBJS    := $(LIBTETRISSH_SRCS:.c=.o)
LIBHTTTP_OBJS       := $(LIBHTTTP_SRCS:.c=.o)
LIBTETRISBRAIN_OBJS := $(LIBTETRISBRAIN_SRCS:.c=.o)
LIBTETRISDB_OBJS    := $(LIBTETRISDB_SRCS:.c=.o)
LIBCOMMON_OBJS      := $(LIBCOMMON_SRCS:.c=.o)
LIBTETRISUI_OBJS         := $(LIBTETRISUI_SRCS:.c=.o)

# Pattern rule: compile .c -> .o
%.o: %.c $(HEADERS)
	$(CC) $(CFLAGS) -c $< -o $@

$(LIB_DIR)/libtetrisauth.a: $(LIBTETRISAUTH_OBJS)
	ar rcs $@ $^

$(LIB_DIR)/libtetrissh.a: $(LIBTETRISSH_OBJS)
	ar rcs $@ $^

$(LIB_DIR)/libhtttp.a: $(LIBHTTTP_OBJS)
	ar rcs $@ $^

$(LIB_DIR)/libtetrisbrain.a: $(LIBTETRISBRAIN_OBJS)
	ar rcs $@ $^

$(LIB_DIR)/libtetrisdb.a: $(LIBTETRISDB_OBJS)
	ar rcs $@ $^

$(LIB_DIR)/libcommon.a: $(LIBCOMMON_OBJS)
	ar rcs $@ $^

$(LIB_DIR)/libtetrisui.a: $(LIBTETRISUI_OBJS)
	ar rcs $@ $^

# === Binaries ===
tetrish: $(wildcard src/tetrish/*.c) $(TETRISH_LIB_SRCS) $(LIBS) $(HEADERS)
	$(CC) $(CFLAGS) $(filter %.c,$^) -o $@ $(LDFLAGS) $(LDLIBS)

# Each system program is its own binary, linked with the shared lib sources.
$(BIN_DIR)/%: src/tetrish/system_programs/%.c $(TETRISH_LIB_SRCS) $(HEADERS)
	$(CC) $(CFLAGS) $(filter %.c,$^) -o $@

# tetrisd and the session binary are two separate programs: tetrisd forks and
# execs bin/session per client (SESSION_BIN in tetrisd.c), so session.c has its
# own main() and must not be linked into tetrisd.
#
# src/tetrisctl/control_plane.c is the daemon-side half of the control plane - the whole
# feature lives under src/tetrisctl, but this half runs INSIDE tetrisd as its
# own thread, so it links here and not into bin/tetrisctl.
$(BIN_DIR)/tetrisd: src/tetrisd/tetrisd.c src/tetrisd/room.c src/tetrisctl/control_plane.c $(LIBS) $(HEADERS)
	$(CC) $(CFLAGS) $(filter %.c,$^) -o $@ $(LDFLAGS) $(LDLIBS)

$(BIN_DIR)/session: src/tetrisd/session.c $(LIBS) $(HEADERS)
	$(CC) $(CFLAGS) $(filter %.c,$^) -o $@ $(LDFLAGS) $(LDLIBS)

$(BIN_DIR)/tetrislogd: $(wildcard src/tetrislogd/*.c) $(LIBS) $(HEADERS)
	$(CC) $(CFLAGS) $(filter %.c,$^) -o $@ $(LDFLAGS) $(LDLIBS)

# Sources listed explicitly rather than wildcarded: src/tetrisctl also holds
# control_plane.c, the daemon-side half of the control plane, which reads the room tables
# and belongs to bin/tetrisd. Wildcarding this directory would pull it into the
# CLI and fail to link on client_count and friends.
$(BIN_DIR)/tetrisctl: src/tetrisctl/tetrisctl.c $(LIBS) $(HEADERS)
	$(CC) $(CFLAGS) $(filter %.c,$^) -o $@ $(LDFLAGS) $(LDLIBS)

# One-shot launcher for the shared SocketRunner: preflight, provision, exec the
# JVM, exit. NOT a daemon and NOT run under dspawn - it needs the child's exit
# status and it needs the JVM's stderr to land in var/log/tetrisdb.err rather
# than /dev/null. See docs/adr/0002-starting-the-shared-socketrunner.md.
$(BIN_DIR)/tetrisdb: $(wildcard src/tetrisdb/*.c) $(LIBS) $(HEADERS)
	$(CC) $(CFLAGS) $(filter %.c,$^) -o $@ $(LDFLAGS) $(LDLIBS)

# tetrisu is the only binary that draws, so -ltetrisui/-lncurses are scoped here
# rather than added to the global LDLIBS.
$(BIN_DIR)/tetrisu: LDLIBS += -ltetrisui -lncurses
$(BIN_DIR)/tetrisu: $(wildcard src/tetrisu/*.c) $(LIBS) $(HEADERS)
	$(CC) $(CFLAGS) $(filter %.c,$^) -o $@ $(LDFLAGS) $(LDLIBS)

clean:
	rm -rf $(BIN_DIR)/* $(LIB_DIR)/*.a src/*/*.o src/*/*/*.o
# === Tests ===
$(BIN_DIR)/test_session: tests/test_session.c $(LIB_DIR)/libtetrissh.a $(HEADERS)
	$(CC) $(CFLAGS) tests/test_session.c -o $(BIN_DIR)/test_session $(LDFLAGS) -ltetrissh -lssl -lcrypto
  
# No OpenSSL: libhtttp is byte buffers only.
# End-to-end: execs the real bin/tetrislogd, so it depends on that binary.
$(BIN_DIR)/test_htttp: tests/test_htttp.c $(LIB_DIR)/libhtttp.a $(HEADERS)
	$(CC) $(CFLAGS) tests/test_htttp.c -o $(BIN_DIR)/test_htttp $(LDFLAGS) -lhtttp

$(BIN_DIR)/test_logd: tests/test_logd.c $(LIB_DIR)/libcommon.a $(HEADERS)
	$(CC) $(CFLAGS) tests/test_logd.c -o $(BIN_DIR)/test_logd $(LDFLAGS) -lcommon

# Spawns a real PipeRunner child; skips those cases when java or the jar is
# missing, so this stays runnable on a machine without a JVM.
$(BIN_DIR)/test_db: tests/test_db.c $(LIB_DIR)/libtetrisdb.a $(LIB_DIR)/libcommon.a $(HEADERS)
	$(CC) $(CFLAGS) tests/test_db.c -o $(BIN_DIR)/test_db $(LDFLAGS) -ltetrisdb -lcommon -lpthread

# libtetrisauth's entry point. Section C spawns a real SocketRunner and skips
# when java or the jar is missing; TETRISH_REQUIRE_RUNNER=1 turns that skip
# into a failure, and CI sets it. Sections A and B need neither.
$(BIN_DIR)/test_auth: tests/test_auth.c $(LIBS) $(HEADERS)
	$(CC) $(CFLAGS) $(filter %.c,$^) -o $@ $(LDFLAGS) $(LDLIBS)

# The token layer, compiled against the SOURCE of jwt.c, b64url.c and json.c,
# and linked with -lcrypto ONLY - no -lssl, no -ltetrissh, no -ltetrisauth.
#
# That is not a convenience, it is the assertion: these files exist to be
# copied into another tree, and #53's whole argument rests on them depending on
# nothing but <openssl/hmac.h> and <openssl/crypto.h>. An
# #include "libtetrissh/..." added to either breaks this link immediately, on
# `make test`, instead of surviving until someone tries the copy.
$(BIN_DIR)/test_jwt: tests/test_jwt.c src/libtetrisauth/jwt.c \
                     src/libtetrisauth/jwt_helper/b64url.c \
                     src/libtetrisauth/jwt_helper/json.c $(HEADERS)
	$(CC) $(CFLAGS) $(filter %.c,$^) -o $@ $(LDFLAGS) -lcrypto

# The .tetrishrc surface: sample.tetrishrc against the exported key tables, in
# both directions, plus defaults, invalid values, namespace ownership, socket
# bounds and missing files. It links each owning parser at its public seam.
$(BIN_DIR)/test_rc: tests/test_rc.c src/tetrislogd/config.c $(BIN_DIR)/tetrislogd $(LIB_DIR)/libtetrisauth.a $(LIB_DIR)/libtetrisdb.a $(LIB_DIR)/libcommon.a $(HEADERS)
	$(CC) $(CFLAGS) tests/test_rc.c src/tetrislogd/config.c -o $@ $(LDFLAGS) -ltetrisauth -ltetrisdb -lcommon

# Public CLI seam: execs bin/tetrisdb start, check and stop against isolated
# working directories. Most cases script the java boundary; the real-runner
# case visibly skips when java or db/dist/simpledb.jar is unavailable.
$(BIN_DIR)/test_tetrisdb: tests/test_tetrisdb.c $(BIN_DIR)/tetrisdb $(HEADERS)
	$(CC) $(CFLAGS) tests/test_tetrisdb.c -o $@ -lpthread

# Grid rules, garbage included. Pure logic - linked against the brain sources
# rather than the .a, so it builds and runs even when the rest of the tree does
# not (no OpenSSL, no htttp, no ncurses).
$(BIN_DIR)/test_board: tests/test_board.c $(LIBTETRISBRAIN_SRCS) $(HEADERS)
	$(CC) $(CFLAGS) $(filter %.c,$^) -o $@

# Admin-side IPC: drives room.c over socketpairs. No crypto, no htttp, no fork,
# so it needs neither bin/session nor OpenSSL - just room.c itself.
$(BIN_DIR)/test_room: tests/test_room.c src/tetrisd/room.c $(HEADERS)
	$(CC) $(CFLAGS) $(filter %.c,$^) -o $@

# The control plane's verbs, driven over socketpairs like test_room: no fork, no
# TCP, no handshake. Linked against control_plane.c and room.c directly rather than a .a,
# because neither is packaged as a library - they are tetrisd's own sources.
$(BIN_DIR)/test_ctl: tests/test_ctl.c src/tetrisctl/control_plane.c src/tetrisd/room.c $(LIB_DIR)/libhtttp.a $(HEADERS)
	$(CC) $(CFLAGS) $(filter %.c,$^) -o $@ $(LDFLAGS) -lhtttp

# GUI harnesses. Both are interactive (ncurses), so they are NOT part of `test`.
# Deliberately linked against sources, not the .a libs: no tetrissh/htttp/OpenSSL
# needed, so these build and run even when the rest of the tree does not.
#   test_render_fixtures - hand-built GameStates, renderer in isolation
#   test_gameui          - playable local game, renderer + brain together
# Links the whole brain, not just piece.c: render.c calls tetrisbrain_ghost to
# derive the hard-drop preview. The fixtures still hand-build every GameState -
# the brain is only asked a pure question about one - but the isolation is no
# longer at the link level.
$(BIN_DIR)/test_render_fixtures: tests/test_render_fixtures.c src/tetrisu/render.c $(LIBTETRISBRAIN_SRCS) $(HEADERS)
	$(CC) $(CFLAGS) $(filter %.c,$^) -o $@ -lncurses

$(BIN_DIR)/test_gameui: tests/test_gameui.c src/tetrisu/render.c $(LIBTETRISBRAIN_SRCS) $(HEADERS)
	$(CC) $(CFLAGS) $(filter %.c,$^) -o $@ -lncurses

# Scripted full game: real brain, real inputs, with assertions. Its --dump mode
# is headless, so unlike the other two this one can also run unattended.
$(BIN_DIR)/test_render_playthrough: tests/test_render_playthrough.c src/tetrisu/render.c $(LIBTETRISBRAIN_SRCS) $(HEADERS)
	$(CC) $(CFLAGS) $(filter %.c,$^) -o $@ -lncurses

# Manual-gravity keyboard harness: 't' is the only thing that ticks, so the
# game only moves when you press a key. Fixed seed by default, so a sequence
# of keystrokes reproduces exactly.
$(BIN_DIR)/test_render_input: tests/test_render_input.c src/tetrisu/render.c $(LIBTETRISBRAIN_SRCS) $(HEADERS)
	$(CC) $(CFLAGS) $(filter %.c,$^) -o $@ -lncurses

.PHONY: gui
gui: dirs $(BIN_DIR)/test_render_fixtures $(BIN_DIR)/test_gameui \
          $(BIN_DIR)/test_render_playthrough $(BIN_DIR)/test_render_input
  
# Needs a running bin/tetrisd and real certs, so it is NOT part of `make test`.
$(BIN_DIR)/test_client: tests/test_client.c src/tetrisu/net.c src/tetrisu/mock.c $(LIBS) $(HEADERS)
	$(CC) $(CFLAGS) $(filter %.c,$^) -o $@ $(LDFLAGS) $(LDLIBS)

# Same two sources as test_client, but through the mock backend only - no
# server, no certs, no terminal - so unlike test_client this one DOES run under
# `make test`. It covers the client half of the attempt rule, which
# docs/libtetrisauth.md describes as implemented twice and which nothing
# asserted before.
$(BIN_DIR)/test_authcount: tests/test_authcount.c src/tetrisu/net.c src/tetrisu/mock.c $(LIBS) $(HEADERS)
	$(CC) $(CFLAGS) $(filter %.c,$^) -o $@ $(LDFLAGS) $(LDLIBS)

#
# test_room was built but never run: it has had a rule since before this map,
# with a comment arguing it is cheap (no crypto, no htttp, no fork), and then
# it was simply absent from this recipe. Unlike gui and test_client it carries
# no comment excusing itself, so that was an omission rather than a decision.
# It joins now because room.c is about to carry auth's display name, and an
# untested room.c is not an acceptable place to land that.
#
# test_auth, test_jwt and test_rc are implemented and run here with the rest of
# the non-interactive suite.
#
.PHONY: test
test: dirs $(BIN_DIR)/test_session $(BIN_DIR)/test_htttp $(BIN_DIR)/test_logd \
      $(BIN_DIR)/test_board $(BIN_DIR)/test_room $(BIN_DIR)/test_db \
      $(BIN_DIR)/test_auth $(BIN_DIR)/test_jwt $(BIN_DIR)/test_rc \
      $(BIN_DIR)/test_ctl $(BIN_DIR)/test_tetrisdb $(BIN_DIR)/test_authcount \
      $(BIN_DIR)/tetrislogd
	./$(BIN_DIR)/test_board
	./$(BIN_DIR)/test_room
	./$(BIN_DIR)/test_session
	./$(BIN_DIR)/test_htttp
	./$(BIN_DIR)/test_logd
	./$(BIN_DIR)/test_rc
	./$(BIN_DIR)/test_tetrisdb
	./$(BIN_DIR)/test_ctl
	./$(BIN_DIR)/test_db
	./$(BIN_DIR)/test_jwt
	./$(BIN_DIR)/test_auth
	./$(BIN_DIR)/test_authcount

.PHONY: start
start: clean all
	./tetrish
