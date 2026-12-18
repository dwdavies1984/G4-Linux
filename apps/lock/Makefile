# SPDX-License-Identifier: GPL-2.0-or-later
# g4-lock: G4 Linux's lock screen and screen saver (lock.h says how it fits together).
#   make && make DESTDIR=... install

PREFIX ?= /usr
LIBEXECDIR ?= $(PREFIX)/libexec/g4-lock
SAVERDIR ?= $(PREFIX)/libexec/g4linux/savers
DESTDIR ?=
CC ?= cc
PKG_CONFIG ?= pkg-config
CFLAGS ?= -O2 -pipe
LDFLAGS ?=

override CFLAGS += -std=gnu11 -Wall -Wextra -DLIBEXEC='"$(LIBEXECDIR)"' -DSAVERS='"$(SAVERDIR)"'

# The locker: Xlib and its extensions only.
LOCK_PKGS = x11 xext xscrnsaver xrandr xcomposite
LOCK_SRC = main.c locker.c saver.c state.c settings.c idle.c
LOCK_OBJ = $(LOCK_SRC:.c=.o)
# The lock screen and the drift saver: cairo, Pango and gdk-pixbuf, no GTK.
UI_PKGS = x11 xrandr cairo cairo-xlib pangocairo gdk-pixbuf-2.0 glib-2.0
SAVER_PKGS = x11 cairo cairo-xlib gdk-pixbuf-2.0 glib-2.0

all: g4-lock g4-lock-ui g4-lock-auth savers/drift

$(LOCK_OBJ): %.o: %.c lock.h Makefile
	$(CC) $(CFLAGS) $(shell $(PKG_CONFIG) --cflags $(LOCK_PKGS)) -c -o $@ $<

g4-lock: $(LOCK_OBJ)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(LOCK_OBJ) $(shell $(PKG_CONFIG) --libs $(LOCK_PKGS)) -lm

g4-lock-ui: ui.c picture.h Makefile
	$(CC) $(CFLAGS) $(shell $(PKG_CONFIG) --cflags $(UI_PKGS)) $(LDFLAGS) -o $@ ui.c $(shell $(PKG_CONFIG) --libs $(UI_PKGS)) -lm

g4-lock-auth: auth.c Makefile
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ auth.c -lpam

savers/drift: savers/drift.c picture.h Makefile
	$(CC) $(CFLAGS) $(shell $(PKG_CONFIG) --cflags $(SAVER_PKGS)) $(LDFLAGS) -o $@ savers/drift.c $(shell $(PKG_CONFIG) --libs $(SAVER_PKGS)) -lm

install: all
	install -d $(DESTDIR)$(PREFIX)/bin $(DESTDIR)$(LIBEXECDIR) $(DESTDIR)$(SAVERDIR) \
		$(DESTDIR)/etc/pam.d $(DESTDIR)$(PREFIX)/share/g4linux
	install -m 755 g4-lock $(DESTDIR)$(PREFIX)/bin/g4-lock
	install -m 755 g4-lock-ui g4-lock-auth $(DESTDIR)$(LIBEXECDIR)/
	install -m 755 pbbuttonsd-event g4-sleep $(DESTDIR)$(LIBEXECDIR)/
	install -d $(DESTDIR)$(PREFIX)/lib/elogind/system-sleep $(DESTDIR)/etc/elogind/logind.conf.d \
		$(DESTDIR)/etc/elogind/sleep.conf.d
	install -m 755 elogind-system-sleep $(DESTDIR)$(PREFIX)/lib/elogind/system-sleep/g4-lock
	install -m 644 logind-g4linux.conf $(DESTDIR)/etc/elogind/logind.conf.d/20-g4linux-lid.conf
	install -m 644 sleep-g4linux.conf $(DESTDIR)/etc/elogind/sleep.conf.d/20-g4linux-sleep.conf
	install -m 755 savers/drift $(DESTDIR)$(SAVERDIR)/drift
	install -m 644 savers/drift.saver $(DESTDIR)$(SAVERDIR)/drift.saver
	install -m 644 g4-lock.pam $(DESTDIR)/etc/pam.d/g4-lock
	install -m 644 lock.conf $(DESTDIR)$(PREFIX)/share/g4linux/lock.conf

clean:
	rm -f g4-lock g4-lock-ui g4-lock-auth savers/drift $(LOCK_OBJ)

.PHONY: all install clean
