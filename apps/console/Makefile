# SPDX-License-Identifier: GPL-2.0-or-later
# Console: G4 Linux's logs (g4-console), and g4-console-read (for logs only root may
# read, run through pkexec).
#   make            build g4-console
#   make install    install it (DESTDIR and PREFIX honoured)

PREFIX ?= /usr
DESTDIR ?=
CC ?= cc
PKG_CONFIG ?= pkg-config
CFLAGS ?= -O2
# Kept apart from CFLAGS, so a CFLAGS given on the command line keeps them.
WARN = -std=gnu11 -Wall -Wextra
LDFLAGS ?=

PKGS = gtk+-3.0 gio-unix-2.0
PKG_CFLAGS := $(shell $(PKG_CONFIG) --cflags $(PKGS))
PKG_LIBS := $(shell $(PKG_CONFIG) --libs $(PKGS))

SRCS = main.c sources.c parse.c view.c window.c
OBJS = $(SRCS:.c=.o)

all: g4-console

g4-console: $(OBJS)
	$(CC) $(WARN) $(CFLAGS) $(LDFLAGS) -o $@ $(OBJS) $(PKG_LIBS)

%.o: %.c console.h
	$(CC) $(WARN) $(CFLAGS) $(CPPFLAGS) $(PKG_CFLAGS) -c -o $@ $<

install: g4-console
	install -d $(DESTDIR)$(PREFIX)/bin $(DESTDIR)$(PREFIX)/libexec/g4linux $(DESTDIR)$(PREFIX)/share/applications \
		$(DESTDIR)$(PREFIX)/share/icons/hicolor/128x128/apps $(DESTDIR)$(PREFIX)/share/polkit-1/actions
	install -m 0755 g4-console $(DESTDIR)$(PREFIX)/bin/g4-console
	install -m 0755 g4-console-read $(DESTDIR)$(PREFIX)/libexec/g4linux/g4-console-read
	install -m 0644 g4-console.desktop $(DESTDIR)$(PREFIX)/share/applications/g4-console.desktop
	install -m 0644 g4-console.png $(DESTDIR)$(PREFIX)/share/icons/hicolor/128x128/apps/g4-console.png
	install -m 0644 org.g4linux.console.policy $(DESTDIR)$(PREFIX)/share/polkit-1/actions/org.g4linux.console.policy

clean:
	rm -f $(OBJS) g4-console

.PHONY: all install clean
