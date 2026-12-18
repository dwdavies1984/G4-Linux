# SPDX-License-Identifier: GPL-2.0-or-later
# g4-terminal: G4 Linux's Terminal (GTK 3 and VTE 2.91).
#   make && make DESTDIR=... install

PREFIX ?= /usr
DESTDIR ?=
CC ?= cc
PKG_CONFIG ?= pkg-config
CFLAGS ?= -O2 -pipe
LDFLAGS ?=

PKGS = gtk+-3.0 vte-2.91
override CFLAGS += -std=gnu11 -Wall -Wextra $(shell $(PKG_CONFIG) --cflags $(PKGS))
LDLIBS += $(shell $(PKG_CONFIG) --libs $(PKGS))

SRC = main.c args.c profiles.c window.c prefs.c
OBJ = $(SRC:.c=.o)

all: g4-terminal

g4-terminal: $(OBJ)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(OBJ) $(LDLIBS)

$(OBJ): terminal.h Makefile

install: g4-terminal
	install -d $(DESTDIR)$(PREFIX)/bin $(DESTDIR)$(PREFIX)/share/applications
	install -m 755 g4-terminal $(DESTDIR)$(PREFIX)/bin/g4-terminal
	install -m 644 g4-terminal.desktop $(DESTDIR)$(PREFIX)/share/applications/g4-terminal.desktop

clean:
	rm -f g4-terminal $(OBJ)

.PHONY: all install clean
