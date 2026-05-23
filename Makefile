CC      := cc
CFLAGS  := -Wall -Wextra -O2 -Iinclude
LDFLAGS := -Llib
LDLIBS  := -ltetrissh -lhtttp -ltetrisbrain -lssl -lcrypto -lpthread
OPENSSL := $(shell brew --prefix openssl)
CFLAGS  += -I$(OPENSSL)/include
LDFLAGS += -L$(OPENSSL)/lib

BIN_DIR := bin
LIB_DIR := lib

LIBS := $(LIB_DIR)/libtetrissh.a $(LIB_DIR)/libhtttp.a $(LIB_DIR)/libtetrisbrain.a
BINS := $(BIN_DIR)/tetrish $(BIN_DIR)/tetrisd $(BIN_DIR)/tetrislogd $(BIN_DIR)/tetrisctl $(BIN_DIR)/tetrisu

.PHONY: all clean dirs
all: dirs $(LIBS) $(BINS)

dirs:
	@mkdir -p $(BIN_DIR) $(LIB_DIR) var/log var/run

# === Libraries ===
$(LIB_DIR)/libtetrissh.a: src/libtetrissh/tetrissh.c
	$(CC) $(CFLAGS) -c $< -o src/libtetrissh/tetrissh.o
	ar rcs $@ src/libtetrissh/tetrissh.o

$(LIB_DIR)/libhtttp.a: src/libhtttp/htttp.c
	$(CC) $(CFLAGS) -c $< -o src/libhtttp/htttp.o
	ar rcs $@ src/libhtttp/htttp.o

$(LIB_DIR)/libtetrisbrain.a: src/libtetrisbrain/tetrisbrain.c
	$(CC) $(CFLAGS) -c $< -o src/libtetrisbrain/tetrisbrain.o
	ar rcs $@ src/libtetrisbrain/tetrisbrain.o

# === Binaries ===
$(BIN_DIR)/tetrish: src/tetrish/main.c $(LIBS)
	$(CC) $(CFLAGS) $< -o $@ $(LDFLAGS) $(LDLIBS)

$(BIN_DIR)/tetrisd: src/tetrisd/main.c $(LIBS)
	$(CC) $(CFLAGS) $< -o $@ $(LDFLAGS) $(LDLIBS)

$(BIN_DIR)/tetrislogd: src/tetrislogd/main.c $(LIBS)
	$(CC) $(CFLAGS) $< -o $@ $(LDFLAGS) $(LDLIBS)

$(BIN_DIR)/tetrisctl: src/tetrisctl/main.c $(LIBS)
	$(CC) $(CFLAGS) $< -o $@ $(LDFLAGS) $(LDLIBS)

$(BIN_DIR)/tetrisu: src/tetrisu/main.c $(LIBS)
	$(CC) $(CFLAGS) $< -o $@ $(LDFLAGS) $(LDLIBS)

clean:
	rm -rf $(BIN_DIR)/* $(LIB_DIR)/*.a src/*/*.o