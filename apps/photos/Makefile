# SPDX-License-Identifier: GPL-2.0-or-later
# g4-photos: G4 Linux's Photos (GTK 3, SQLite, libjpeg).
#   make && make DESTDIR=... install

PREFIX ?= /usr
DESTDIR ?=
CC ?= cc
PKG_CONFIG ?= pkg-config
CFLAGS ?= -O2 -pipe
LDFLAGS ?=

PKGS = gtk+-3.0 sqlite3 libjpeg x11
override CFLAGS += -std=gnu11 -Wall -Wextra -DG_LOG_DOMAIN=\"g4-photos\" $(shell $(PKG_CONFIG) --cflags $(PKGS))
LDLIBS += $(shell $(PKG_CONFIG) --libs $(PKGS)) -lm

SRC = main.c window.c grid.c viewer.c thumbs.c scan.c db.c exif.c import.c rotate.c
OBJ = $(SRC:.c=.o)

all: g4-photos

g4-photos: $(OBJ)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(OBJ) $(LDLIBS)

$(OBJ): photos.h db.h Makefile

install: g4-photos
	install -d $(DESTDIR)$(PREFIX)/bin $(DESTDIR)$(PREFIX)/share/applications \
		$(DESTDIR)$(PREFIX)/share/icons/hicolor/scalable/apps $(DESTDIR)$(PREFIX)/share/icons/hicolor/128x128/apps
	install -m 755 g4-photos $(DESTDIR)$(PREFIX)/bin/g4-photos
	install -m 644 g4-photos.desktop $(DESTDIR)$(PREFIX)/share/applications/g4-photos.desktop
	install -m 644 g4-photos.svg $(DESTDIR)$(PREFIX)/share/icons/hicolor/scalable/apps/g4-photos.svg
	install -m 644 g4-photos.png $(DESTDIR)$(PREFIX)/share/icons/hicolor/128x128/apps/g4-photos.png

clean:
	rm -f g4-photos $(OBJ)

.PHONY: all install clean
