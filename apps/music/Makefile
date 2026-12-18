# SPDX-License-Identifier: GPL-2.0-or-later
# Music (g4-music): G4 Linux's music player and internet radio.
PREFIX ?= /usr
DESTDIR ?=
PKG_CONFIG ?= pkg-config
CC ?= cc
CFLAGS ?= -O2
PKGS = gtk+-3.0 gdk-x11-3.0 gstreamer-1.0 gstreamer-pbutils-1.0 gstreamer-tag-1.0 taglib_c json-glib-1.0 libsoup-3.0 gl x11
override CFLAGS += -std=gnu11 -Wall -Wextra $(shell $(PKG_CONFIG) --cflags $(PKGS)) \
	-DMUSIC_DATADIR='"$(PREFIX)/share/g4linux/music"'
override LDLIBS += $(shell $(PKG_CONFIG) --libs $(PKGS)) -lm

SRCS = main.c library.c player.c panel.c grid.c pages.c views.c covers.c radio.c online.c cd.c mpris.c
OBJS = $(SRCS:.c=.o)

all: g4-music

g4-music: $(OBJS)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(OBJS) $(LDLIBS)

%.o: %.c music.h g4menu.h g4glass.h g4frame.h
	$(CC) $(CFLAGS) -c -o $@ $<

install: g4-music
	install -Dm755 g4-music $(DESTDIR)$(PREFIX)/bin/g4-music
	install -Dm644 g4-music.desktop $(DESTDIR)$(PREFIX)/share/applications/g4-music.desktop
	install -Dm644 stations.json $(DESTDIR)$(PREFIX)/share/g4linux/music/stations.json

clean:
	rm -f g4-music $(OBJS)

.PHONY: all install clean
