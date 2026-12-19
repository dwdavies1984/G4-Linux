# SPDX-License-Identifier: GPL-2.0-or-later
# g4-play: games opened for emulators with no window of their own (Mednafen).
PKG_CONFIG ?= pkg-config
CFLAGS ?= -O2
PKGS = gtk+-3.0
override CFLAGS += -std=gnu11 -Wall -Wextra $(shell $(PKG_CONFIG) --cflags $(PKGS))
override LDLIBS += $(shell $(PKG_CONFIG) --libs $(PKGS))

all: g4-play
g4-play: g4-play.c
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $< $(LDLIBS)
clean:
	rm -f g4-play
.PHONY: all clean
