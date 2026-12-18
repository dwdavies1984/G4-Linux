# SPDX-License-Identifier: GPL-2.0-or-later
# Dictionary: G4 Linux's dictionary and thesaurus (g4-dictionary), and g4-define (a
# word's meaning on the command line, for Search).
#   make                build them
#   make install        install them (DESTDIR and PREFIX honoured)
#   (The words themselves come with g4linux/dictionary-data, an App Store add-on:
#   WordNet's database and the CMU Pronouncing Dictionary, in /usr/share/g4linux/dictionary.)

PREFIX ?= /usr
DESTDIR ?=
CC ?= cc
PKG_CONFIG ?= pkg-config
CFLAGS ?= -O2
# Kept apart from CFLAGS, so a CFLAGS given on the command line keeps them.
WARN = -std=gnu11 -Wall -Wextra
LDFLAGS ?=

GTK_CFLAGS := $(shell $(PKG_CONFIG) --cflags gtk+-3.0)
GTK_LIBS := $(shell $(PKG_CONFIG) --libs gtk+-3.0)
GLIB_CFLAGS := $(shell $(PKG_CONFIG) --cflags glib-2.0)
GLIB_LIBS := $(shell $(PKG_CONFIG) --libs glib-2.0)

SRCS = main.c window.c entry.c lookup.c
OBJS = $(SRCS:.c=.o) wn.o

all: g4-dictionary g4-define

g4-dictionary: $(OBJS)
	$(CC) $(WARN) $(CFLAGS) $(LDFLAGS) -o $@ $(OBJS) $(GTK_LIBS)

g4-define: define.o wn.o
	$(CC) $(WARN) $(CFLAGS) $(LDFLAGS) -o $@ define.o wn.o $(GLIB_LIBS)

wn.o: wn.c wn.h
	$(CC) $(WARN) $(CFLAGS) $(CPPFLAGS) $(GLIB_CFLAGS) -c -o $@ $<

define.o: define.c wn.h
	$(CC) $(WARN) $(CFLAGS) $(CPPFLAGS) $(GLIB_CFLAGS) -c -o $@ $<

%.o: %.c dictionary.h wn.h
	$(CC) $(WARN) $(CFLAGS) $(CPPFLAGS) $(GTK_CFLAGS) -c -o $@ $<

install: g4-dictionary g4-define
	install -d $(DESTDIR)$(PREFIX)/bin $(DESTDIR)$(PREFIX)/share/applications $(DESTDIR)$(PREFIX)/share/icons/hicolor/128x128/apps
	install -m 0755 g4-dictionary g4-define $(DESTDIR)$(PREFIX)/bin/
	install -m 0644 g4-dictionary.desktop $(DESTDIR)$(PREFIX)/share/applications/g4-dictionary.desktop
	install -m 0644 g4-dictionary.png $(DESTDIR)$(PREFIX)/share/icons/hicolor/128x128/apps/g4-dictionary.png

clean:
	rm -f $(OBJS) define.o g4-dictionary g4-define

.PHONY: all install clean
