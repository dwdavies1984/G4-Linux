# SPDX-License-Identifier: GPL-2.0-or-later
# g4-videos: G4 Linux's Videos (GTK 3, libmpv).
#   make && make DESTDIR=... install

PREFIX ?= /usr
DESTDIR ?=
CC ?= cc
PKG_CONFIG ?= pkg-config
CFLAGS ?= -O2 -pipe
LDFLAGS ?=

PKGS = gtk+-3.0 mpv x11
override CFLAGS += -std=gnu11 -Wall -Wextra -DG_LOG_DOMAIN=\"g4-videos\" $(shell $(PKG_CONFIG) --cflags $(PKGS))
LDLIBS += $(shell $(PKG_CONFIG) --libs $(PKGS)) -ldl -lm

SRC = main.c engine.c player.c library.c thumbs.c store.c disc.c
OBJ = $(SRC:.c=.o)

all: g4-videos

g4-videos: $(OBJ)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(OBJ) $(LDLIBS)

$(OBJ): videos.h Makefile

install: g4-videos
	install -d $(DESTDIR)$(PREFIX)/bin $(DESTDIR)$(PREFIX)/share/applications \
		$(DESTDIR)$(PREFIX)/share/icons/hicolor/scalable/apps $(DESTDIR)$(PREFIX)/share/icons/hicolor/128x128/apps
	install -m 755 g4-videos $(DESTDIR)$(PREFIX)/bin/g4-videos
	install -m 644 g4-videos.desktop $(DESTDIR)$(PREFIX)/share/applications/g4-videos.desktop
	install -m 644 g4-videos.svg $(DESTDIR)$(PREFIX)/share/icons/hicolor/scalable/apps/g4-videos.svg
	install -m 644 g4-videos.png $(DESTDIR)$(PREFIX)/share/icons/hicolor/128x128/apps/g4-videos.png

clean:
	rm -f g4-videos $(OBJ)

.PHONY: all install clean
