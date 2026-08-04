CC      := cc
CFLAGS  := -Wall -Wextra -O2 -Iinclude
LDFLAGS := -Llib
LDLIBS  := -ltetrissh -lhtttp -ltetrisbrain -ltetrisdb -lcommon -lssl -lcrypto -lpthread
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
HEADERS := $(shell find include -name '*.h' 2>/dev/null)

LIBS := $(LIB_DIR)/libtetrissh.a $(LIB_DIR)/libhtttp.a $(LIB_DIR)/libtetrisbrain.a \
        $(LIB_DIR)/libtetrisdb.a $(LIB_DIR)/libcommon.a $(LIB_DIR)/libtetrisui.a

# tetrish system programs (sys, ...) compiled as standalone binaries, PA1-style.
TETRISH_LIB_SRCS := $(wildcard src/tetrish/lib/*.c)
SYSPROG_SRCS     := $(wildcard src/tetrish/system_programs/*.c)
SYSPROG_BINS     := $(SYSPROG_SRCS:src/tetrish/system_programs/%.c=$(BIN_DIR)/%)

BINS := tetrish $(BIN_DIR)/tetrisd $(BIN_DIR)/session $(BIN_DIR)/tetrislogd $(BIN_DIR)/tetrisctl $(BIN_DIR)/tetrisu $(SYSPROG_BINS)

.PHONY: all clean dirs
all: dirs $(LIBS) $(BINS)

dirs:
	@mkdir -p $(BIN_DIR) $(LIB_DIR) var/log var/run

# === Libraries ===
LIBTETRISSH_SRCS    := $(wildcard src/libtetrissh/*.c)
LIBHTTTP_SRCS       := $(wildcard src/libhtttp/*.c)
LIBTETRISBRAIN_SRCS := $(wildcard src/libtetrisbrain/*.c)
LIBTETRISDB_SRCS    := $(wildcard src/libtetrisdb/*.c)
LIBCOMMON_SRCS      := $(wildcard src/libcommon/*.c)
LIBTETRISUI_SRCS         := $(wildcard src/libtetrisui/*.c)

LIBTETRISSH_OBJS    := $(LIBTETRISSH_SRCS:.c=.o)
LIBHTTTP_OBJS       := $(LIBHTTTP_SRCS:.c=.o)
LIBTETRISBRAIN_OBJS := $(LIBTETRISBRAIN_SRCS:.c=.o)
LIBTETRISDB_OBJS    := $(LIBTETRISDB_SRCS:.c=.o)
LIBCOMMON_OBJS      := $(LIBCOMMON_SRCS:.c=.o)
LIBTETRISUI_OBJS         := $(LIBTETRISUI_SRCS:.c=.o)

# Pattern rule: compile .c -> .o
%.o: %.c $(HEADERS)
	$(CC) $(CFLAGS) -c $< -o $@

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
$(BIN_DIR)/tetrisd: src/tetrisd/tetrisd.c src/tetrisd/room.c $(LIBS) $(HEADERS)
	$(CC) $(CFLAGS) $(filter %.c,$^) -o $@ $(LDFLAGS) $(LDLIBS)

$(BIN_DIR)/session: src/tetrisd/session.c $(LIBS) $(HEADERS)
	$(CC) $(CFLAGS) $(filter %.c,$^) -o $@ $(LDFLAGS) $(LDLIBS)

$(BIN_DIR)/tetrislogd: $(wildcard src/tetrislogd/*.c) $(LIBS) $(HEADERS)
	$(CC) $(CFLAGS) $(filter %.c,$^) -o $@ $(LDFLAGS) $(LDLIBS)

$(BIN_DIR)/tetrisctl: $(wildcard src/tetrisctl/*.c) $(LIBS) $(HEADERS)
	$(CC) $(CFLAGS) $(filter %.c,$^) -o $@ $(LDFLAGS) $(LDLIBS)

# tetrisu is the only binary that draws, so -ltetrisui/-lncurses are scoped here
# rather than added to the global LDLIBS.
#
# auth_prototype.c is filtered out rather than wildcarded in: it is a throwaway
# harness with its own main(), so linking it here would be a duplicate symbol.
TETRISU_SRCS := $(filter-out src/tetrisu/auth_prototype.c,$(wildcard src/tetrisu/*.c))

$(BIN_DIR)/tetrisu: LDLIBS += -ltetrisui -lncurses
$(BIN_DIR)/tetrisu: $(TETRISU_SRCS) $(LIBS) $(HEADERS)
	$(CC) $(CFLAGS) $(filter %.c,$^) -o $@ $(LDFLAGS) $(LDLIBS)

clean:
	rm -rf $(BIN_DIR)/* $(LIB_DIR)/*.a src/*/*.o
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
$(BIN_DIR)/test_db: tests/test_db.c $(LIB_DIR)/libtetrisdb.a $(HEADERS)
	$(CC) $(CFLAGS) tests/test_db.c -o $(BIN_DIR)/test_db $(LDFLAGS) -ltetrisdb -lpthread

# Grid rules, garbage included. Pure logic - linked against the brain sources
# rather than the .a, so it builds and runs even when the rest of the tree does
# not (no OpenSSL, no htttp, no ncurses).
$(BIN_DIR)/test_board: tests/test_board.c $(LIBTETRISBRAIN_SRCS) $(HEADERS)
	$(CC) $(CFLAGS) $(filter %.c,$^) -o $@

# Admin-side IPC: drives room.c over socketpairs. No crypto, no htttp, no fork,
# so it needs neither bin/session nor OpenSSL - just room.c itself.
$(BIN_DIR)/test_room: tests/test_room.c src/tetrisd/room.c $(HEADERS)
	$(CC) $(CFLAGS) $(filter %.c,$^) -o $@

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

# THROWAWAY: the issue #50 auth-screen prototype. Linked against libtetrisui
# only - no net.c, no tetrissh, no OpenSSL - so it builds and runs even when
# the rest of the tree does not. Delete this target with the prototype.
$(BIN_DIR)/proto_auth: src/tetrisu/auth_prototype.c $(LIB_DIR)/libtetrisui.a $(HEADERS)
	$(CC) $(CFLAGS) $< -o $@ $(LDFLAGS) -ltetrisui -lncurses

.PHONY: proto-auth
proto-auth: dirs $(BIN_DIR)/proto_auth
	./$(BIN_DIR)/proto_auth

.PHONY: gui
gui: dirs $(BIN_DIR)/test_render_fixtures $(BIN_DIR)/test_gameui \
          $(BIN_DIR)/test_render_playthrough $(BIN_DIR)/test_render_input
  
# Needs a running bin/tetrisd and real certs, so it is NOT part of `make test`.
$(BIN_DIR)/test_client: tests/test_client.c src/tetrisu/net.c src/tetrisu/mock.c $(LIBS) $(HEADERS)
	$(CC) $(CFLAGS) $(filter %.c,$^) -o $@ $(LDFLAGS) $(LDLIBS)

.PHONY: test
test: dirs $(BIN_DIR)/test_session $(BIN_DIR)/test_htttp $(BIN_DIR)/test_logd \
      $(BIN_DIR)/test_board $(BIN_DIR)/test_db $(BIN_DIR)/tetrislogd
	./$(BIN_DIR)/test_board
	./$(BIN_DIR)/test_session
	./$(BIN_DIR)/test_htttp
	./$(BIN_DIR)/test_logd
	./$(BIN_DIR)/test_db

.PHONY: start
start: clean all
	./tetrish