# SPDX-License-Identifier: GPL-2.0-or-later
# Font Book: G4 Linux's fonts (g4-fontbook).
#   make            build g4-fontbook
#   make install    install it (DESTDIR and PREFIX honoured)

PREFIX ?= /usr
DESTDIR ?=
CC ?= cc
PKG_CONFIG ?= pkg-config
CFLAGS ?= -O2
# Kept apart from CFLAGS, so a CFLAGS given on the command line keeps them.
WARN = -std=gnu11 -Wall -Wextra
LDFLAGS ?=

PKGS = gtk+-3.0 pangoft2 fontconfig freetype2
PKG_CFLAGS := $(shell $(PKG_CONFIG) --cflags $(PKGS))
PKG_LIBS := $(shell $(PKG_CONFIG) --libs $(PKGS))

SRCS = main.c fonts.c preview.c window.c
OBJS = $(SRCS:.c=.o)

all: g4-fontbook

g4-fontbook: $(OBJS)
	$(CC) $(WARN) $(CFLAGS) $(LDFLAGS) -o $@ $(OBJS) $(PKG_LIBS)

%.o: %.c fontbook.h
	$(CC) $(WARN) $(CFLAGS) $(CPPFLAGS) $(PKG_CFLAGS) -c -o $@ $<

install: g4-fontbook
	install -d $(DESTDIR)$(PREFIX)/bin $(DESTDIR)$(PREFIX)/share/applications $(DESTDIR)$(PREFIX)/share/icons/hicolor/128x128/apps
	install -m 0755 g4-fontbook $(DESTDIR)$(PREFIX)/bin/g4-fontbook
	install -m 0644 g4-fontbook.desktop $(DESTDIR)$(PREFIX)/share/applications/g4-fontbook.desktop
	install -m 0644 g4-fontbook.png $(DESTDIR)$(PREFIX)/share/icons/hicolor/128x128/apps/g4-fontbook.png

clean:
	rm -f $(OBJS) g4-fontbook

.PHONY: all install clean
