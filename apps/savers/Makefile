# SPDX-License-Identifier: GPL-2.0-or-later
# G4 Linux's own screen savers, for its lock screen (apps/lock/SAVERS.md): Aurora,
# Southern Cross, Glass G4 and Photos, each a program of its own sharing
# saver.c (OpenGL 1.3, a gentle cairo version where there's none).
#   make && make DESTDIR=... install

PREFIX ?= /usr
SAVERDIR ?= $(PREFIX)/libexec/g4linux/savers
DESTDIR ?=
CC ?= cc
PKG_CONFIG ?= pkg-config
CFLAGS ?= -O2 -pipe
LDFLAGS ?=

override CFLAGS += -std=gnu11 -Wall -Wextra

PKGS = x11 gl cairo cairo-xlib
# Photos reads pictures with gdk-pixbuf, on a thread of its own.
PHOTO_PKGS = $(PKGS) gdk-pixbuf-2.0 glib-2.0

GL_SAVERS = aurora southern-cross glass-g4
SAVERS = $(GL_SAVERS) photos

all: $(SAVERS)

saver.o: saver.c saver.h Makefile
	$(CC) $(CFLAGS) $(shell $(PKG_CONFIG) --cflags $(PKGS)) -c -o $@ saver.c

$(GL_SAVERS): %: %.c saver.o saver.h Makefile
	$(CC) $(CFLAGS) $(shell $(PKG_CONFIG) --cflags $(PKGS)) $(LDFLAGS) -o $@ $< saver.o \
		$(shell $(PKG_CONFIG) --libs $(PKGS)) -lm

photos: photos.c saver.o saver.h Makefile
	$(CC) $(CFLAGS) -pthread $(shell $(PKG_CONFIG) --cflags $(PHOTO_PKGS)) $(LDFLAGS) -o $@ photos.c saver.o \
		$(shell $(PKG_CONFIG) --libs $(PHOTO_PKGS)) -lm -pthread

install: all
	install -d $(DESTDIR)$(SAVERDIR)
	for s in $(SAVERS); do \
		install -m 755 $$s $(DESTDIR)$(SAVERDIR)/$$s && \
		install -m 644 $$s.saver $(DESTDIR)$(SAVERDIR)/$$s.saver || exit 1; \
	done

clean:
	rm -f $(SAVERS) saver.o

.PHONY: all install clean
