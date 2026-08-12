CC      := cc
CFLAGS  := -Wall -Wextra -Werror=unused-result -O2 -Iinclude -Itests/support
LDFLAGS := -Llib
LDLIBS  := -ltetrisauth -ltetrissh -lhtttp -ltetrisbrain -ltetrisdb -ltetrisutil -lssl -lcrypto -lpthread
CLIENT_LDLIBS := -ltetrissh -lhtttp -ltetrisbrain -ltetrisui -ltetrisutil -lssl -lcrypto -lncurses

IS_CLANG := $(shell $(CC) -dM -E - </dev/null | grep -c __clang__)
ifeq ($(IS_CLANG),0)
CFLAGS += -Wno-format-truncation
endif

# Homebrew OpenSSL, when brew is on PATH (macOS). Elsewhere - Linux, where
# apt's libssl-dev already puts headers and libs on the compiler's and
# linker's default search paths - this stays empty rather than injecting
# -I/include -L/lib, which name real but irrelevant directories on most Linux
# systems and would shadow the actual OpenSSL install with nothing.
OPENSSL := $(shell command -v brew >/dev/null 2>&1 && brew --prefix openssl)
ifneq ($(OPENSSL),)
CFLAGS  += -I$(OPENSSL)/include
LDFLAGS += -L$(OPENSSL)/lib
endif

BIN_DIR := bin
TEST_BIN_DIR := $(BIN_DIR)/tests
BENCHMARK_BIN_DIR := $(BIN_DIR)/benchmark
LIB_DIR := lib

HEADERS := $(shell find include src -name '*.h' 2>/dev/null)
TEST_HEADERS := $(shell find tests/support -name '*.h' 2>/dev/null)

LIBS := $(LIB_DIR)/libtetrisauth.a $(LIB_DIR)/libtetrissh.a $(LIB_DIR)/libhtttp.a \
        $(LIB_DIR)/libtetrisbrain.a $(LIB_DIR)/libtetrisdb.a $(LIB_DIR)/libtetrisutil.a \
        $(LIB_DIR)/libtetrisui.a

CLIENT_LIBS := $(LIB_DIR)/libtetrissh.a $(LIB_DIR)/libhtttp.a \
               $(LIB_DIR)/libtetrisbrain.a $(LIB_DIR)/libtetrisutil.a \
               $(LIB_DIR)/libtetrisui.a

# tetrish system programs (sys, ...) compiled as standalone binaries, PA1-style.
TETRISH_LIB_SRCS := $(wildcard src/tetrish/lib/*.c)
SYSPROG_SRCS     := $(wildcard src/tetrish/system_programs/*.c)
SYSPROG_BINS     := $(SYSPROG_SRCS:src/tetrish/system_programs/%.c=$(BIN_DIR)/%)

BINS := tetrish $(BIN_DIR)/tetrisd $(BIN_DIR)/session $(BIN_DIR)/tetrislogd $(BIN_DIR)/tetrisctl $(BIN_DIR)/tetrisdb $(BIN_DIR)/tetrisu $(SYSPROG_BINS)

.PHONY: all client clean dirs java rc secret start
all: dirs rc secret java $(LIBS) $(BINS)

start: clean all
	./tetrish

client: dirs rc tetrish $(BIN_DIR)/tetrisu

java:
	ant -f db/build.xml

dirs:
	@mkdir -p $(BIN_DIR) $(TEST_BIN_DIR) $(BENCHMARK_BIN_DIR) $(LIB_DIR) var/log var/run

secret:
	@[ -f auth/jwt_secret ] || { mkdir -p auth && umask 077 && \
	  openssl rand -out auth/jwt_secret.tmp 32 && \
	  chmod 600 auth/jwt_secret.tmp && \
	  mv auth/jwt_secret.tmp auth/jwt_secret && \
	  echo "generated auth/jwt_secret (32 bytes, mode 0600)"; }

RC_ROOT := $(subst |,\|,$(subst &,\&,$(subst \,\\,$(CURDIR))))

rc:
	@[ -f .tetrishrc ] || { sed 's|PATH_TO_THIS_PROGRAM|$(RC_ROOT)|g' \
	  sample.tetrishrc > .tetrishrc.tmp && mv .tetrishrc.tmp .tetrishrc && \
	  echo "installed .tetrishrc from sample.tetrishrc (PATH -> $(CURDIR))"; } \
	  || { rm -f .tetrishrc.tmp; exit 1; }

# === Libraries ===

LIBTETRISAUTH_SRCS  := $(wildcard src/libtetrisauth/*.c) \
                       $(wildcard src/libtetrisauth/lib/*.c)
LIBTETRISSH_SRCS    := $(wildcard src/libtetrissh/*.c)
LIBHTTTP_SRCS       := $(wildcard src/libhtttp/*.c)
LIBTETRISBRAIN_SRCS := $(wildcard src/libtetrisbrain/*.c)
LIBTETRISDB_SRCS    := $(wildcard src/libtetrisdb/*.c) \
                       $(wildcard src/libtetrisdb/pipe/*.c) \
                       $(wildcard src/libtetrisdb/socket/*.c)
LIBTETRISUTIL_SRCS      := $(wildcard src/libtetrisutil/*.c)
LIBTETRISUI_SRCS         := $(wildcard src/libtetrisui/*.c)

LIBTETRISAUTH_OBJS  := $(LIBTETRISAUTH_SRCS:.c=.o)
LIBTETRISSH_OBJS    := $(LIBTETRISSH_SRCS:.c=.o)
LIBHTTTP_OBJS       := $(LIBHTTTP_SRCS:.c=.o)
LIBTETRISBRAIN_OBJS := $(LIBTETRISBRAIN_SRCS:.c=.o)
LIBTETRISDB_OBJS    := $(LIBTETRISDB_SRCS:.c=.o)
LIBTETRISUTIL_OBJS      := $(LIBTETRISUTIL_SRCS:.c=.o)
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

$(LIB_DIR)/libtetrisutil.a: $(LIBTETRISUTIL_OBJS)
	ar rcs $@ $^

$(LIB_DIR)/libtetrisui.a: $(LIBTETRISUI_OBJS)
	ar rcs $@ $^

# === Binaries ===
tetrish: $(wildcard src/tetrish/*.c) $(TETRISH_LIB_SRCS) $(HEADERS)
	$(CC) $(CFLAGS) $(filter %.c,$^) -o $@

$(BIN_DIR)/%: src/tetrish/system_programs/%.c $(TETRISH_LIB_SRCS) $(HEADERS)
	$(CC) $(CFLAGS) $(filter %.c,$^) -o $@

# Overrides the pattern rule above: dspawn2 and dcheck are the two system
# programs that read .tetrishrc's dspawn_pid_dir through libtetrisutil/rc.h's
# rc_get() (dspawn2 to write its pidfile, dcheck to find it), so both need
# -ltetrisutil where every other system program is self-contained in
# TETRISH_LIB_SRCS.
$(BIN_DIR)/dspawn2: src/tetrish/system_programs/dspawn2.c $(TETRISH_LIB_SRCS) $(LIB_DIR)/libtetrisutil.a $(HEADERS)
	$(CC) $(CFLAGS) src/tetrish/system_programs/dspawn2.c $(TETRISH_LIB_SRCS) -o $@ $(LDFLAGS) -ltetrisutil

$(BIN_DIR)/dcheck: src/tetrish/system_programs/dcheck.c $(TETRISH_LIB_SRCS) $(LIB_DIR)/libtetrisutil.a $(HEADERS)
	$(CC) $(CFLAGS) src/tetrish/system_programs/dcheck.c $(TETRISH_LIB_SRCS) -o $@ $(LDFLAGS) -ltetrisutil

$(BIN_DIR)/tetrisd: src/tetrisd/tetrisd.c src/tetrisd/room.c src/tetrisctl/control_plane.c $(LIBS) $(HEADERS)
	$(CC) $(CFLAGS) $(filter %.c,$^) -o $@ $(LDFLAGS) $(LDLIBS)

$(BIN_DIR)/session: src/tetrisd/session.c src/tetrisd/history.c $(LIBS) $(HEADERS)
	$(CC) $(CFLAGS) $(filter %.c,$^) -o $@ $(LDFLAGS) $(LDLIBS)

$(BIN_DIR)/tetrislogd: $(wildcard src/tetrislogd/*.c) $(LIBS) $(HEADERS)
	$(CC) $(CFLAGS) $(filter %.c,$^) -o $@ $(LDFLAGS) $(LDLIBS)

# Listed rather than wildcarded: src/tetrisctl also holds control_plane.c, the
# daemon-side half, which links into bin/tetrisd and not here.
#
# src/tetrisd/history.c is the read seam the dashboard's history block and
# BEST column query directly - see include/tetrisd/history.h. It has no
# library of its own (one file, two binaries: bin/session and bin/tetrisctl),
# so it is compiled straight into each, matching src/tetrisctl/control_plane.c's
# own reverse case.
$(BIN_DIR)/tetrisctl: LDLIBS += -ltetrisui -lncurses
$(BIN_DIR)/tetrisctl: src/tetrisctl/tetrisctl.c src/tetrisctl/ctl_client.c \
                      src/tetrisctl/ctl_lifecycle.c src/tetrisctl/ctl_logtail.c \
                      src/tetrisctl/ctl_tui.c src/tetrisd/history.c \
                      $(LIBS) $(HEADERS)
	$(CC) $(CFLAGS) $(filter %.c,$^) -o $@ $(LDFLAGS) $(LDLIBS)

$(BIN_DIR)/tetrisdb: $(wildcard src/tetrisdb/*.c) $(LIBS) $(HEADERS)
	$(CC) $(CFLAGS) $(filter %.c,$^) -o $@ $(LDFLAGS) $(LDLIBS)


$(BIN_DIR)/tetrisu: $(wildcard src/tetrisu/*.c) $(CLIENT_LIBS) $(HEADERS)
	$(CC) $(CFLAGS) $(filter %.c,$^) -o $@ $(LDFLAGS) $(CLIENT_LDLIBS)

clean:
	rm -rf $(BIN_DIR)/* $(LIB_DIR)/*.a src/*/*.o src/*/*/*.o
# === Tests ===
$(TEST_BIN_DIR)/test_session: tests/integration/test_session.c $(LIB_DIR)/libtetrissh.a $(LIB_DIR)/libtetrisutil.a $(HEADERS)
	$(CC) $(CFLAGS) tests/integration/test_session.c -o $(TEST_BIN_DIR)/test_session $(LDFLAGS) -ltetrissh -ltetrisutil -lssl -lcrypto

$(TEST_BIN_DIR)/test_htttp: tests/unit/test_htttp.c $(LIB_DIR)/libhtttp.a $(LIB_DIR)/libtetrisutil.a $(HEADERS)
	$(CC) $(CFLAGS) tests/unit/test_htttp.c -o $(TEST_BIN_DIR)/test_htttp $(LDFLAGS) -lhtttp -ltetrisutil

$(TEST_BIN_DIR)/test_logd: tests/integration/test_logd.c src/tetrisd/room.c $(BIN_DIR)/tetrisctl $(LIB_DIR)/libhtttp.a $(LIB_DIR)/libtetrisbrain.a $(LIB_DIR)/libtetrisutil.a $(HEADERS)
	$(CC) $(CFLAGS) tests/integration/test_logd.c src/tetrisd/room.c -o $(TEST_BIN_DIR)/test_logd $(LDFLAGS) -lhtttp -ltetrisbrain -ltetrisutil

$(TEST_BIN_DIR)/test_db: tests/integration/test_db.c src/tetrisdb/runner.c $(LIB_DIR)/libtetrisdb.a $(LIB_DIR)/libtetrisutil.a $(HEADERS)
	$(CC) $(CFLAGS) -Isrc $(filter %.c,$^) -o $(TEST_BIN_DIR)/test_db $(LDFLAGS) -ltetrisdb -ltetrisutil -lpthread

$(TEST_BIN_DIR)/test_history: tests/integration/test_history.c src/tetrisdb/runner.c src/tetrisd/history.c $(LIBS) $(HEADERS)
	$(CC) $(CFLAGS) -Isrc $(filter %.c,$^) -o $@ $(LDFLAGS) $(LDLIBS)

$(TEST_BIN_DIR)/test_auth: tests/integration/test_auth.c src/tetrisdb/runner.c $(LIBS) $(HEADERS)
	$(CC) $(CFLAGS) -Isrc/libtetrisauth/lib -Isrc/tetrisdb $(filter %.c,$^) -o $@ $(LDFLAGS) $(LDLIBS)

$(TEST_BIN_DIR)/test_race_cond: tests/stress/test_race_cond.c src/tetrisdb/runner.c src/tetrisd/history.c $(LIBS) $(HEADERS)
	$(CC) $(CFLAGS) -Isrc $(filter %.c,$^) -o $@ $(LDFLAGS) $(LDLIBS)

$(TEST_BIN_DIR)/test_token: tests/unit/test_token.c src/libtetrisauth/lib/token.c src/libtetrisauth/lib/hex.c $(LIB_DIR)/libtetrisutil.a $(HEADERS)
	$(CC) $(CFLAGS) -Isrc/libtetrisauth/lib $(filter %.c,$^) -o $@ $(LDFLAGS) -ltetrisutil -lcrypto

$(TEST_BIN_DIR)/test_rc: tests/integration/test_rc.c src/tetrislogd/config.c $(LIBS) $(HEADERS)
	$(CC) $(CFLAGS) -Isrc/libtetrisauth/lib $(filter %.c,$^) -o $@ $(LDFLAGS) $(LDLIBS)

$(TEST_BIN_DIR)/test_tetrisdb: tests/integration/test_tetrisdb.c $(BIN_DIR)/tetrisdb $(HEADERS)
	$(CC) $(CFLAGS) tests/integration/test_tetrisdb.c -o $@ -lpthread

$(TEST_BIN_DIR)/test_board: tests/unit/test_board.c $(LIBTETRISBRAIN_SRCS) $(LIB_DIR)/libtetrisutil.a $(HEADERS)
	$(CC) $(CFLAGS) $(filter %.c,$^) -o $@ $(LDFLAGS) -ltetrisutil

$(TEST_BIN_DIR)/test_room: tests/integration/test_room.c src/tetrisd/room.c $(LIB_DIR)/libtetrisutil.a $(HEADERS)
	$(CC) $(CFLAGS) $(filter %.c,$^) -o $@ $(LDFLAGS) -ltetrisutil

$(TEST_BIN_DIR)/test_shell: tests/e2e/test_shell.c tetrish $(HEADERS)
	$(CC) $(CFLAGS) tests/e2e/test_shell.c -o $@

$(TEST_BIN_DIR)/test_ctl: tests/integration/test_ctl.c src/tetrisctl/control_plane.c src/tetrisd/room.c $(LIB_DIR)/libhtttp.a $(LIB_DIR)/libtetrisutil.a $(HEADERS)
	$(CC) $(CFLAGS) $(filter %.c,$^) -o $@ $(LDFLAGS) -lhtttp -ltetrisutil

# The client half: JSON bodies decoded into structs. No socket, no daemon and
# no terminal, so unlike the GUI harnesses this one runs unattended.
$(TEST_BIN_DIR)/test_ctl_client: tests/unit/test_ctl_client.c src/tetrisctl/ctl_client.c $(LIB_DIR)/libhtttp.a $(LIB_DIR)/libtetrisutil.a $(HEADERS)
	$(CC) $(CFLAGS) $(filter %.c,$^) -o $@ $(LDFLAGS) -lhtttp -ltetrisutil

# The dashboard's log pane, file-in/lines-out. Production initialization reads
# log_path through libtetrisutil; tests use logtail_init_at() with scratch files.
$(TEST_BIN_DIR)/test_ctl_logtail: tests/unit/test_ctl_logtail.c src/tetrisctl/ctl_logtail.c $(LIB_DIR)/libtetrisutil.a $(HEADERS)
	$(CC) $(CFLAGS) $(filter %.c,$^) -o $@ $(LDFLAGS) -ltetrisutil

$(TEST_BIN_DIR)/test_ctl_saturation: tests/stress/test_ctl_saturation.c src/tetrisu/net.c $(BIN_DIR)/tetrisd $(BIN_DIR)/session $(BIN_DIR)/tetrisctl $(LIBS) $(HEADERS)
	$(CC) $(CFLAGS) tests/stress/test_ctl_saturation.c src/tetrisu/net.c -o $@ $(LDFLAGS) $(LDLIBS)

$(TEST_BIN_DIR)/test_load: tests/stress/test_load.c src/tetrisu/net.c $(BIN_DIR)/tetrisd $(BIN_DIR)/session $(LIBS) $(HEADERS)
	$(CC) $(CFLAGS) tests/stress/test_load.c src/tetrisu/net.c -o $@ $(LDFLAGS) $(LDLIBS)

$(TEST_BIN_DIR)/test_render_fixtures: tests/manual/test_render_fixtures.c src/tetrisu/render.c $(LIBTETRISBRAIN_SRCS) $(LIB_DIR)/libtetrisutil.a $(HEADERS)
	$(CC) $(CFLAGS) $(filter %.c,$^) -o $@ $(LDFLAGS) -ltetrisutil -lncurses

$(TEST_BIN_DIR)/test_gameui: tests/manual/test_gameui.c src/tetrisu/render.c $(LIBTETRISBRAIN_SRCS) $(LIB_DIR)/libtetrisutil.a $(HEADERS)
	$(CC) $(CFLAGS) $(filter %.c,$^) -o $@ $(LDFLAGS) -ltetrisutil -lncurses

$(TEST_BIN_DIR)/test_render_playthrough: tests/manual/test_render_playthrough.c src/tetrisu/render.c $(LIBTETRISBRAIN_SRCS) $(LIB_DIR)/libtetrisutil.a $(HEADERS)
	$(CC) $(CFLAGS) $(filter %.c,$^) -o $@ $(LDFLAGS) -ltetrisutil -lncurses

$(TEST_BIN_DIR)/test_render_input: tests/manual/test_render_input.c src/tetrisu/render.c $(LIBTETRISBRAIN_SRCS) $(LIB_DIR)/libtetrisutil.a $(HEADERS)
	$(CC) $(CFLAGS) $(filter %.c,$^) -o $@ $(LDFLAGS) -ltetrisutil -lncurses

$(TEST_BIN_DIR)/test_tetrisu_terminal: tests/e2e/test_tetrisu_terminal.c $(BIN_DIR)/tetrisu $(LIB_DIR)/libtetrisui.a $(HEADERS)
	$(CC) $(CFLAGS) tests/e2e/test_tetrisu_terminal.c -o $@ $(LDFLAGS) -ltetrisui -lncurses

.PHONY: gui test-ui
gui test-ui: dirs $(TEST_BIN_DIR)/test_render_fixtures $(TEST_BIN_DIR)/test_gameui \
          $(TEST_BIN_DIR)/test_render_playthrough $(TEST_BIN_DIR)/test_render_input

$(TEST_BIN_DIR)/test_client: tests/unit/test_client.c src/tetrisu/net.c $(LIBS) $(HEADERS)
	$(CC) $(CFLAGS) $(filter %.c,$^) -o $@ $(LDFLAGS) $(LDLIBS)

$(BENCHMARK_BIN_DIR)/test_benchmark_support: tests/unit/test_benchmark_support.c \
	benchmarks/support/benchmark.c benchmarks/support/benchmark.h $(TEST_HEADERS)
	$(CC) $(CFLAGS) -Ibenchmarks/support tests/unit/test_benchmark_support.c \
		benchmarks/support/benchmark.c -o $@ -lm

BENCHMARK_TEST_CFLAGS := $(CFLAGS) -Ibenchmarks/support -Ibenchmarks/system \
	-Ibenchmarks/lifecycle -Ibenchmarks/logger -Ibenchmarks/database \
	-Ibenchmarks/auth -Ibenchmarks/battle_royale

$(BENCHMARK_BIN_DIR)/test_system_metrics: tests/unit/test_system_metrics.c \
	benchmarks/system/system_metrics.c benchmarks/support/benchmark.c
	$(CC) $(BENCHMARK_TEST_CFLAGS) $(filter %.c,$^) -o $@ -lm

$(BENCHMARK_BIN_DIR)/test_system_rate_saturation: \
	tests/unit/test_system_rate_saturation.c benchmarks/system/rate_saturation.c \
	benchmarks/support/benchmark.c
	$(CC) $(BENCHMARK_TEST_CFLAGS) $(filter %.c,$^) -o $@ -lm

$(BENCHMARK_BIN_DIR)/test_lifecycle_benchmark: \
	tests/unit/test_lifecycle_benchmark.c benchmarks/lifecycle/lifecycle.c \
	benchmarks/support/benchmark.c
	$(CC) $(BENCHMARK_TEST_CFLAGS) $(filter %.c,$^) -o $@ -lm

$(BENCHMARK_BIN_DIR)/test_logger_benchmark: tests/unit/test_logger_benchmark.c \
	benchmarks/logger/logger_metrics.c
	$(CC) $(BENCHMARK_TEST_CFLAGS) $(filter %.c,$^) -o $@

$(BENCHMARK_BIN_DIR)/test_piperunner_benchmark: \
	tests/unit/test_piperunner_benchmark.c benchmarks/database/piperunner.c \
	benchmarks/support/benchmark.c
	$(CC) $(BENCHMARK_TEST_CFLAGS) $(filter %.c,$^) -o $@ -lm

$(BENCHMARK_BIN_DIR)/test_socketrunner_benchmark: \
	tests/unit/test_socketrunner_benchmark.c benchmarks/database/socketrunner.c \
	benchmarks/support/benchmark.c
	$(CC) $(BENCHMARK_TEST_CFLAGS) $(filter %.c,$^) -o $@ -lm

$(BENCHMARK_BIN_DIR)/test_auth_benchmark: tests/unit/test_auth_benchmark.c \
	benchmarks/auth/auth_metrics.c
	$(CC) $(BENCHMARK_TEST_CFLAGS) $(filter %.c,$^) -o $@

$(BENCHMARK_BIN_DIR)/test_baseline_comparison: \
	tests/unit/test_baseline_comparison.c \
	benchmarks/support/baseline_comparison.c
	$(CC) $(BENCHMARK_TEST_CFLAGS) $(filter %.c,$^) -o $@ -lm

$(BENCHMARK_BIN_DIR)/test_tick_fanout_benchmark: \
	tests/unit/test_tick_fanout_benchmark.c benchmarks/system/tick_fanout.c
	$(CC) $(BENCHMARK_TEST_CFLAGS) $(filter %.c,$^) -o $@

$(BENCHMARK_BIN_DIR)/test_battle_royale_benchmark: \
	tests/unit/test_battle_royale_benchmark.c \
	benchmarks/battle_royale/battle_royale.c benchmarks/support/benchmark.c
	$(CC) $(BENCHMARK_TEST_CFLAGS) $(filter %.c,$^) -o $@ -lm

$(TEST_BIN_DIR)/test_htttp_fuzz_smoke: tests/fuzz/test_htttp_fuzz_smoke.c \
	$(LIB_DIR)/libhtttp.a $(LIB_DIR)/libtetrisutil.a $(HEADERS)
	$(CC) $(CFLAGS) $< -o $@ $(LDFLAGS) -lhtttp -ltetrisutil

$(TEST_BIN_DIR)/test_logd_stress: tests/stress/test_logd_stress.c \
	$(BIN_DIR)/tetrislogd $(LIB_DIR)/libtetrisutil.a $(HEADERS)
	$(CC) $(CFLAGS) $< -o $@ $(LDFLAGS) -ltetrisutil -lpthread

$(TEST_BIN_DIR)/test_lifecycle_resources: tests/stress/test_lifecycle_resources.c \
	$(BIN_DIR)/tetrisdb $(BIN_DIR)/tetrisd $(BIN_DIR)/tetrislogd $(HEADERS)
	$(CC) $(CFLAGS) $< -o $@

$(TEST_BIN_DIR)/test_shell_job_control: tests/e2e/test_shell_job_control.c tetrish $(HEADERS)
	$(CC) $(CFLAGS) $< -o $@

$(TEST_BIN_DIR)/test_tetrisd_signals: tests/e2e/test_tetrisd_signals.c \
	src/tetrisu/net.c src/tetrisctl/ctl_client.c $(BIN_DIR)/tetrisd \
	$(BIN_DIR)/session $(BIN_DIR)/tetrislogd $(LIBS) $(HEADERS)
	$(CC) $(CFLAGS) tests/e2e/test_tetrisd_signals.c src/tetrisu/net.c \
		src/tetrisctl/ctl_client.c -o $@ $(LDFLAGS) $(LDLIBS)

$(TEST_BIN_DIR)/test_playable_journey: tests/e2e/test_playable_journey.c \
	$(BIN_DIR)/tetrisu $(BIN_DIR)/tetrisd $(BIN_DIR)/session \
	$(BIN_DIR)/tetrislogd $(HEADERS)
	$(CC) $(CFLAGS) $< -o $@

$(TEST_BIN_DIR)/test_htttp_conformance: tests/e2e/test_htttp_conformance.c \
	$(BIN_DIR)/tetrisd $(BIN_DIR)/session $(LIBS) $(HEADERS)
	$(CC) $(CFLAGS) $< -o $@ $(LDFLAGS) $(LDLIBS)

$(TEST_BIN_DIR)/test_auth_protocol_fuzz_smoke: \
	tests/fuzz/test_auth_protocol_fuzz_smoke.c $(LIBS) $(HEADERS)
	$(CC) $(CFLAGS) -Isrc/libtetrisauth/lib $< -o $@ $(LDFLAGS) -ltetrisauth -ltetrissh \
		-ltetrisutil -lssl -lcrypto -lpthread

$(TEST_BIN_DIR)/test_db_wire_fuzz_smoke: tests/fuzz/test_db_wire_fuzz_smoke.c \
	src/libtetrisdb/wire.c $(HEADERS)
	$(CC) $(CFLAGS) -Isrc/libtetrisdb tests/fuzz/test_db_wire_fuzz_smoke.c \
		src/libtetrisdb/wire.c -o $@

UNIT_TEST_BINS := $(TEST_BIN_DIR)/test_board $(TEST_BIN_DIR)/test_htttp \
	$(TEST_BIN_DIR)/test_token $(TEST_BIN_DIR)/test_client \
	$(TEST_BIN_DIR)/test_ctl_client $(TEST_BIN_DIR)/test_ctl_logtail \
	$(BENCHMARK_BIN_DIR)/test_benchmark_support \
	$(BENCHMARK_BIN_DIR)/test_system_metrics \
	$(BENCHMARK_BIN_DIR)/test_system_rate_saturation \
	$(BENCHMARK_BIN_DIR)/test_lifecycle_benchmark \
	$(BENCHMARK_BIN_DIR)/test_logger_benchmark \
	$(BENCHMARK_BIN_DIR)/test_piperunner_benchmark \
	$(BENCHMARK_BIN_DIR)/test_socketrunner_benchmark \
	$(BENCHMARK_BIN_DIR)/test_auth_benchmark \
	$(BENCHMARK_BIN_DIR)/test_baseline_comparison \
	$(BENCHMARK_BIN_DIR)/test_tick_fanout_benchmark \
	$(BENCHMARK_BIN_DIR)/test_battle_royale_benchmark

INTEGRATION_TEST_BINS := $(TEST_BIN_DIR)/test_session $(TEST_BIN_DIR)/test_logd \
	$(TEST_BIN_DIR)/test_db $(TEST_BIN_DIR)/test_auth \
	$(TEST_BIN_DIR)/test_tetrisdb $(TEST_BIN_DIR)/test_room $(TEST_BIN_DIR)/test_ctl \
	$(TEST_BIN_DIR)/test_history $(TEST_BIN_DIR)/test_rc

E2E_TEST_BINS := $(TEST_BIN_DIR)/test_shell $(TEST_BIN_DIR)/test_tetrisu_terminal \
	$(TEST_BIN_DIR)/test_shell_job_control $(TEST_BIN_DIR)/test_tetrisd_signals \
	$(TEST_BIN_DIR)/test_playable_journey $(TEST_BIN_DIR)/test_htttp_conformance

STRESS_TEST_BINS := $(TEST_BIN_DIR)/test_ctl_saturation $(TEST_BIN_DIR)/test_load \
	$(TEST_BIN_DIR)/test_race_cond $(TEST_BIN_DIR)/test_logd_stress \
	$(TEST_BIN_DIR)/test_lifecycle_resources

FUZZ_TEST_BINS := $(TEST_BIN_DIR)/test_htttp_fuzz_smoke \
	$(TEST_BIN_DIR)/test_auth_protocol_fuzz_smoke \
	$(TEST_BIN_DIR)/test_db_wire_fuzz_smoke

UI_TEST_BINS := $(TEST_BIN_DIR)/test_render_fixtures $(TEST_BIN_DIR)/test_gameui \
	$(TEST_BIN_DIR)/test_render_playthrough $(TEST_BIN_DIR)/test_render_input

RENDER_TEST_BINS := $(TEST_BIN_DIR)/test_render_fixtures \
	$(TEST_BIN_DIR)/test_render_playthrough

FAST_TEST_BINS := $(UNIT_TEST_BINS) $(INTEGRATION_TEST_BINS) $(E2E_TEST_BINS)
TEST_BINS := $(FAST_TEST_BINS) $(STRESS_TEST_BINS) $(UI_TEST_BINS)

$(TEST_BINS): $(TEST_HEADERS)


.PHONY: test test-fast test-unit test-integration test-e2e test-stress \
	test-full test-live-runner test-sanitizer test-stress-sanitizer test-stress-leaks \
	test-fuzz-smoke test-endurance test-coverage test-runner-selftest test-ci

test: test-fast

test-fast: dirs $(FAST_TEST_BINS) $(BIN_DIR)/tetrislogd
	./tests/support/run_all.sh fast \
		$(TEST_BIN_DIR)/test_client::--history-frames \
		$(filter-out $(TEST_BIN_DIR)/test_client,$(UNIT_TEST_BINS)) \
		$(INTEGRATION_TEST_BINS) \
		$(E2E_TEST_BINS)

test-unit: dirs $(UNIT_TEST_BINS)
	./tests/support/run_all.sh fast $(TEST_BIN_DIR)/test_client::--history-frames \
		$(filter-out $(TEST_BIN_DIR)/test_client,$(UNIT_TEST_BINS))

test-integration: dirs $(INTEGRATION_TEST_BINS) $(BIN_DIR)/tetrislogd
	./tests/support/run_all.sh fast $(INTEGRATION_TEST_BINS)

test-e2e: dirs $(E2E_TEST_BINS)
	./tests/support/run_all.sh fast $(E2E_TEST_BINS)

test-stress: dirs $(STRESS_TEST_BINS)
	LOAD_IN_S=$${LOAD_IN_S:-10} TEST_TIMEOUT_S=$${TEST_TIMEOUT_S:-300} \
		./tests/support/run_all.sh full $(STRESS_TEST_BINS)

test-full: dirs $(FAST_TEST_BINS) $(STRESS_TEST_BINS) $(RENDER_TEST_BINS) \
	$(BIN_DIR)/tetrislogd
	LOAD_IN_S=$${LOAD_IN_S:-10} TEST_TIMEOUT_S=$${TEST_TIMEOUT_S:-300} \
		./tests/support/run_all.sh full \
		$(TEST_BIN_DIR)/test_client::--history-frames \
		$(filter-out $(TEST_BIN_DIR)/test_client,$(UNIT_TEST_BINS)) \
		$(INTEGRATION_TEST_BINS) $(E2E_TEST_BINS) $(STRESS_TEST_BINS) \
		$(TEST_BIN_DIR)/test_render_fixtures::--check \
		$(TEST_BIN_DIR)/test_render_playthrough::--dump

test-live-runner: dirs $(TEST_BIN_DIR)/test_db $(TEST_BIN_DIR)/test_auth \
	$(TEST_BIN_DIR)/test_history $(TEST_BIN_DIR)/test_race_cond $(TEST_BIN_DIR)/test_tetrisdb
	./tests/support/run_all.sh live $(TEST_BIN_DIR)/test_db $(TEST_BIN_DIR)/test_auth \
		$(TEST_BIN_DIR)/test_history $(TEST_BIN_DIR)/test_race_cond $(TEST_BIN_DIR)/test_tetrisdb

test-sanitizer:
	$(MAKE) clean
	$(MAKE) test-fast CFLAGS="$(CFLAGS) -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer" \
		LDFLAGS="$(LDFLAGS) -fsanitize=address,undefined"

test-stress-sanitizer:
	$(MAKE) clean
	$(MAKE) dirs $(TEST_BIN_DIR)/test_load CFLAGS="$(CFLAGS) -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer" \
		LDFLAGS="$(LDFLAGS) -fsanitize=address,undefined"
	SETTLE_MS=$${SETTLE_MS:-15000} LOAD_IN_S=$${LOAD_IN_S:-20} TEST_TIMEOUT_S=$${TEST_TIMEOUT_S:-300} \
		./tests/support/run_all.sh full $(TEST_BIN_DIR)/test_load

# macOS-only leak detection for the plain (non-sanitizer) test_load stress
# scenarios (issue #117). Apple Clang's ASan has no LeakSanitizer, so this
# covers the gap left by test-stress-sanitizer (#116), which is ASan-based
# and Linux-only. No-ops with a clear message on other platforms rather than
# duplicating that effort. See tests/support/leak_capture.sh for how it
# captures one report per tetrisd/session process instead of one clobbered
# stream.
test-stress-leaks: dirs $(TEST_BIN_DIR)/test_load
ifeq ($(shell uname),Darwin)
	SETTLE_MS=$${SETTLE_MS:-15000} LOAD_IN_S=$${LOAD_IN_S:-20} TEST_TIMEOUT_S=$${TEST_TIMEOUT_S:-300} \
		./tests/support/leak_capture.sh $(TEST_BIN_DIR)/test_load
else
	@echo "test-stress-leaks: 'leaks' is macOS-only; skipping on $(shell uname)."
	@echo "test-stress-leaks: use 'make test-stress-sanitizer' for Linux/ASan leak detection instead."
endif

test-fuzz-smoke: dirs $(FUZZ_TEST_BINS)
	./tests/support/run_all.sh full $(FUZZ_TEST_BINS)

test-coverage:
	./tests/support/coverage.sh

test-runner-selftest:
	python3 tests/support/test_run_profile.py

test-endurance: dirs $(TEST_BIN_DIR)/test_load
	LOAD_IN_S=3600 TEST_TIMEOUT_S=3900 ./tests/support/run_all.sh full $(TEST_BIN_DIR)/test_load

test-ci: dirs $(FAST_TEST_BINS) $(STRESS_TEST_BINS) $(BIN_DIR)/tetrislogd
	./tests/support/run_all.sh ci \
		$(TEST_BIN_DIR)/test_client::--history-frames \
		$(filter-out $(TEST_BIN_DIR)/test_client,$(UNIT_TEST_BINS)) \
		$(INTEGRATION_TEST_BINS) \
		$(E2E_TEST_BINS) $(STRESS_TEST_BINS)
