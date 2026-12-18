# SPDX-License-Identifier: GPL-2.0-or-later
# g4-stickies: G4 Linux's Stickies (GTK 3).
#   make && make DESTDIR=... install

PREFIX ?= /usr
DESTDIR ?=
CC ?= cc
PKG_CONFIG ?= pkg-config
CFLAGS ?= -O2 -pipe
LDFLAGS ?=

PKGS = gtk+-3.0
override CFLAGS += -std=gnu11 -Wall -Wextra $(shell $(PKG_CONFIG) --cflags $(PKGS))
LDLIBS += $(shell $(PKG_CONFIG) --libs $(PKGS))

all: g4-stickies

g4-stickies: stickies.c linger.h Makefile
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ stickies.c $(LDLIBS)

install: g4-stickies
	install -d $(DESTDIR)$(PREFIX)/bin $(DESTDIR)$(PREFIX)/share/applications \
		$(DESTDIR)$(PREFIX)/share/icons/hicolor/128x128/apps
	install -m 755 g4-stickies $(DESTDIR)$(PREFIX)/bin/g4-stickies
	install -m 644 g4-stickies.desktop $(DESTDIR)$(PREFIX)/share/applications/g4-stickies.desktop
	install -m 644 g4-stickies.png $(DESTDIR)$(PREFIX)/share/icons/hicolor/128x128/apps/g4-stickies.png

clean:
	rm -f g4-stickies

.PHONY: all install clean
