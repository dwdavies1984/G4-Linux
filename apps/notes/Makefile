# SPDX-License-Identifier: GPL-2.0-or-later
# g4-notes: G4 Linux's Notes (GTK 3 and SQLite).
#   make && make DESTDIR=... install

PREFIX ?= /usr
DESTDIR ?=
CC ?= cc
PKG_CONFIG ?= pkg-config
CFLAGS ?= -O2 -pipe
LDFLAGS ?=

PKGS = gtk+-3.0 sqlite3 x11
override CFLAGS += -std=gnu11 -Wall -Wextra $(shell $(PKG_CONFIG) --cflags $(PKGS))
LDLIBS += $(shell $(PKG_CONFIG) --libs $(PKGS))

SRC = main.c store.c editor.c window.c
OBJ = $(SRC:.c=.o)

all: g4-notes

g4-notes: $(OBJ)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(OBJ) $(LDLIBS)

$(OBJ): notes.h Makefile
window.o: g4menu.h g4glass.h
main.o: linger.h

install: g4-notes
	install -d $(DESTDIR)$(PREFIX)/bin $(DESTDIR)$(PREFIX)/share/applications \
		$(DESTDIR)$(PREFIX)/share/icons/hicolor/128x128/apps
	install -m 755 g4-notes $(DESTDIR)$(PREFIX)/bin/g4-notes
	install -m 644 g4-notes.desktop $(DESTDIR)$(PREFIX)/share/applications/g4-notes.desktop
	install -m 644 g4-notes.png $(DESTDIR)$(PREFIX)/share/icons/hicolor/128x128/apps/g4-notes.png

clean:
	rm -f g4-notes $(OBJ)

.PHONY: all install clean
