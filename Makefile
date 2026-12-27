# TFTP 服务器与客户端（C99 + UDP Socket）
CC      = gcc
CFLAGS  := -std=gnu99 -O2 -Wall -Wextra -Werror -Iinclude
COMMON  := src/util.c src/udp.c src/protocol.c src/store.c src/session.c

ifeq ($(OS),Windows_NT)
EXT     := .exe
LDLIBS  := -lws2_32
MKBIN   := if not exist build mkdir build
CLEAN   := rmdir /s /q build
else
EXT     :=
LDLIBS  :=
MKBIN   := mkdir -p build
CLEAN   := rm -rf build
endif

.PHONY: all clean test

all: build/tftp_server$(EXT) build/tftp_cli$(EXT)

build/tftp_server$(EXT): $(COMMON) src/server.c
	@$(MKBIN)
	$(CC) $(CFLAGS) $(COMMON) src/server.c -o $@ $(LDLIBS)

build/tftp_cli$(EXT): $(COMMON) src/client.c
	@$(MKBIN)
	$(CC) $(CFLAGS) $(COMMON) src/client.c -o $@ $(LDLIBS)

build/test_protocol$(EXT): src/protocol.c src/util.c tests/test_protocol.c
	@$(MKBIN)
	$(CC) $(CFLAGS) tests/test_protocol.c src/protocol.c src/util.c -o $@ $(LDLIBS)

test: build/test_protocol$(EXT)
	build/test_protocol$(EXT)

clean:
	-@$(CLEAN)
