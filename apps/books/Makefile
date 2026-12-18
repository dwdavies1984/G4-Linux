# SPDX-License-Identifier: GPL-2.0-or-later
# Books: G4 Linux's e-book reader (g4-books).
#   make            build g4-books
#   make install    install it (DESTDIR and PREFIX honoured)

PREFIX ?= /usr
DESTDIR ?=
CC ?= cc
PKG_CONFIG ?= pkg-config
CFLAGS ?= -O2
# Kept apart from CFLAGS, so a CFLAGS given on the command line keeps them.
WARN = -std=gnu11 -Wall -Wextra
LDFLAGS ?=

PKGS = gtk+-3.0 libarchive libxml-2.0 x11
ifneq ($(shell $(PKG_CONFIG) --exists libarchive libxml-2.0 && echo yes),yes)
$(error libarchive and libxml2 (and their pkg-config files) are needed: app-arch/libarchive dev-libs/libxml2)
endif
PKG_CFLAGS := $(shell $(PKG_CONFIG) --cflags $(PKGS))
PKG_LIBS := $(shell $(PKG_CONFIG) --libs $(PKGS))

SRCS = main.c epub.c render.c state.c reader.c library.c
OBJS = $(SRCS:.c=.o)

all: g4-books

g4-books: $(OBJS)
	$(CC) $(WARN) $(CFLAGS) $(LDFLAGS) -o $@ $(OBJS) $(PKG_LIBS) -lm

%.o: %.c books.h
	$(CC) $(WARN) $(CFLAGS) $(CPPFLAGS) $(PKG_CFLAGS) -c -o $@ $<

install: g4-books
	install -d $(DESTDIR)$(PREFIX)/bin $(DESTDIR)$(PREFIX)/share/applications $(DESTDIR)$(PREFIX)/share/icons/hicolor/128x128/apps
	install -m 0755 g4-books $(DESTDIR)$(PREFIX)/bin/g4-books
	install -m 0644 g4-books.desktop $(DESTDIR)$(PREFIX)/share/applications/g4-books.desktop
	install -m 0644 g4-books.png $(DESTDIR)$(PREFIX)/share/icons/hicolor/128x128/apps/g4-books.png

clean:
	rm -f $(OBJS) g4-books

.PHONY: all install clean
