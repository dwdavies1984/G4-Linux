# SPDX-License-Identifier: GPL-2.0-or-later
# claude-g4: talk to Claude from a terminal on the PowerBook G4.
# Needs libcurl (with OpenSSL), cJSON and GNU readline.

VERSION = 0.1
PREFIX ?= /usr/local
CC ?= cc
CFLAGS ?= -O2 -pipe
override CFLAGS += -std=gnu99 -Wall -Wextra -DVERSION='"$(VERSION)"'
override LDLIBS += -lcurl -lcjson -lreadline

SRC = src/main.c src/api.c src/stream.c src/sse.c src/tools.c src/editor.c src/buf.c src/ui.c
OBJ = $(SRC:.c=.o)

claude-g4: $(OBJ)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(OBJ) $(LDLIBS)

$(OBJ): $(wildcard src/*.h) Makefile

test: claude-g4
	tests/run.sh

install: claude-g4
	install -Dm755 claude-g4 $(DESTDIR)$(PREFIX)/bin/claude-g4

clean:
	rm -f claude-g4 $(OBJ)

.PHONY: test install clean
