# SPDX-License-Identifier: GPL-2.0-or-later
# Help Improve G4 Linux (g4-help), from the App Store.
PKG_CONFIG ?= pkg-config
CFLAGS ?= -O2
override CFLAGS += -std=gnu11 -Wall -Wextra $(shell $(PKG_CONFIG) --cflags gtk+-3.0)
override LDLIBS += $(shell $(PKG_CONFIG) --libs gtk+-3.0)

all: g4-help
g4-help: g4-help.c
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $< $(LDLIBS)
clean:
	rm -f g4-help
.PHONY: all clean
