# SPDX-License-Identifier: GPL-2.0-or-later
# Files: G4 Linux's file browser.
#   make            build g4-files
#   make install    install it (DESTDIR and PREFIX honoured)

PREFIX ?= /usr
DESTDIR ?=
CC ?= cc
PKG_CONFIG ?= pkg-config
CFLAGS ?= -O2
# Kept apart from CFLAGS, so a CFLAGS given on the command line keeps them.
WARN = -std=gnu11 -Wall -Wextra
LDFLAGS ?=

PKGS = gtk+-3.0 gio-2.0 gio-unix-2.0 x11 cairo-xlib
PKG_CFLAGS := $(shell $(PKG_CONFIG) --cflags $(PKGS))
PKG_LIBS := $(shell $(PKG_CONFIG) --libs $(PKGS))

SRCS = main.c window.c loader.c thumbs.c grid.c columns.c covers.c gallery.c preview.c quickview.c info.c ops.c volumes.c \
	tags.c search.c media.c apps.c desktop.c prefs.c celltext.c
OBJS = $(SRCS:.c=.o)

all: g4-files

g4-files: $(OBJS)
	$(CC) $(WARN) $(CFLAGS) $(LDFLAGS) -o $@ $(OBJS) $(PKG_LIBS) -lm

%.o: %.c files.h
	$(CC) $(WARN) $(CFLAGS) $(CPPFLAGS) $(PKG_CFLAGS) -c -o $@ $<

install: g4-files
	install -d $(DESTDIR)$(PREFIX)/bin $(DESTDIR)$(PREFIX)/share/applications
	install -m 0755 g4-files $(DESTDIR)$(PREFIX)/bin/g4-files
	install -m 0644 g4-files.desktop $(DESTDIR)$(PREFIX)/share/applications/g4-files.desktop

clean:
	rm -f $(OBJS) g4-files

.PHONY: all install clean
