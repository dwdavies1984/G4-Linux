# SPDX-License-Identifier: GPL-2.0-or-later
# g4-voicememos: G4 Linux's Voice Memos (GTK 3 and GStreamer: ALSA in, Opus or Vorbis out).
#   make && make DESTDIR=... install

PREFIX ?= /usr
DESTDIR ?=
CC ?= cc
PKG_CONFIG ?= pkg-config
CFLAGS ?= -O2 -pipe
LDFLAGS ?=

PKGS = gtk+-3.0 gstreamer-1.0 x11
override CFLAGS += -std=gnu11 -Wall -Wextra $(shell $(PKG_CONFIG) --cflags $(PKGS))
LDLIBS += $(shell $(PKG_CONFIG) --libs $(PKGS)) -lm

SRC = main.c audio.c memos.c window.c
OBJ = $(SRC:.c=.o)

all: g4-voicememos

g4-voicememos: $(OBJ)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(OBJ) $(LDLIBS)

$(OBJ): voicememos.h Makefile

install: g4-voicememos
	install -d $(DESTDIR)$(PREFIX)/bin $(DESTDIR)$(PREFIX)/share/applications \
		$(DESTDIR)$(PREFIX)/share/icons/hicolor/128x128/apps
	install -m 755 g4-voicememos $(DESTDIR)$(PREFIX)/bin/g4-voicememos
	install -m 644 g4-voicememos.desktop $(DESTDIR)$(PREFIX)/share/applications/g4-voicememos.desktop
	install -m 644 g4-voicememos.png $(DESTDIR)$(PREFIX)/share/icons/hicolor/128x128/apps/g4-voicememos.png

clean:
	rm -f g4-voicememos $(OBJ)

.PHONY: all install clean
