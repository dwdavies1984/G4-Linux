# SPDX-License-Identifier: GPL-2.0-or-later
# g4-calendar: G4 Linux's Calendar (GTK 3, libical, libsoup 3, libxml2).
#   make && make DESTDIR=... install
#
# The CalDAV/CardDAV sync and accounts are in ../dav (shared with Contacts; the
# package's tarball carries a copy). LIBSECRET=1 keeps passwords in the keyring
# (libsecret) where one runs; without it they go in a file only you can read.
#
# Reminders' alerts are linked in, so one helper (g4-calendar --daemon) gives both:
# from the installed libg4reminders.a (pkg-config g4-reminders), or else from
# ../reminders in the source tree; REMINDERS=0 leaves them out. Its objects are
# joined into one and all but its two entry points made local (objcopy), so its own
# names (store_load...) can't clash with Calendar's.

PREFIX ?= /usr
DESTDIR ?=
CC ?= cc
OBJCOPY ?= objcopy
AR ?= ar
PKG_CONFIG ?= pkg-config
CFLAGS ?= -O2 -pipe
LDFLAGS ?=
LIBSECRET ?= $(shell $(PKG_CONFIG) --exists libsecret-1 2>/dev/null && echo 1 || echo 0)

PKGS = gtk+-3.0 libical libsoup-3.0 libxml-2.0 x11
ifeq ($(LIBSECRET),1)
PKGS += libsecret-1
override CFLAGS += -DHAVE_LIBSECRET
endif

REM_LIB := $(shell $(PKG_CONFIG) --exists g4-reminders 2>/dev/null && \
	echo "$$($(PKG_CONFIG) --variable=libdir g4-reminders)/g4linux/libg4reminders.a")
REM_SRC := $(wildcard ../reminders/alerts.c)
ifeq ($(REMINDERS),0)
REM_OBJ =
else ifneq ($(REM_LIB),)
REM_OBJ = reminder-alerts.o
REM_CFLAGS = $(shell $(PKG_CONFIG) --cflags g4-reminders)
else ifneq ($(REM_SRC),)
REM_OBJ = reminder-alerts.o
REM_CFLAGS = -I../reminders
else
REM_OBJ =
endif
ifneq ($(REM_OBJ),)
override CFLAGS += -DWITH_REMINDERS $(REM_CFLAGS)
endif

override CFLAGS += -std=gnu11 -Wall -Wextra $(shell $(PKG_CONFIG) --cflags $(PKGS))
LDLIBS += $(shell $(PKG_CONFIG) --libs $(PKGS)) -lm

# The login keychain's client (g4linux/keychain): from the source tree, or as installed.
# With it, passwords are kept in the login keychain whenever its service runs.
KC_DIR ?= $(firstword $(wildcard ../keychain /usr/share/g4linux/keychain))
ifneq ($(KC_DIR),)
override CFLAGS += -DHAVE_KEYCHAIN -I$(KC_DIR)
KC_OBJ = kc-client.o
endif

SRC = main.c settings.c time.c store.c recur.c birthdays.c grid.c month.c year.c window.c editor.c prefs.c io.c daemon.c selftest.c
DAV = accounts.c http.c sync.c accounts-ui.c
OBJ = $(SRC:.c=.o) $(DAV:%.c=dav-%.o)

all: g4-calendar

g4-calendar: $(OBJ) $(REM_OBJ) $(KC_OBJ)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(OBJ) $(REM_OBJ) $(KC_OBJ) $(LDLIBS)

kc-client.o: $(KC_DIR)/kc-client.c $(KC_DIR)/kc-client.h
	$(CC) $(CFLAGS) -c -o $@ $<

$(SRC:.c=.o): cal.h ../dav/dav.h Makefile

dav-%.o: ../dav/%.c ../dav/dav.h Makefile
	$(CC) $(CFLAGS) -c -o $@ $<

reminder-alerts.o: Makefile
	rm -rf rem.tmp && mkdir rem.tmp
ifneq ($(REM_LIB),)
	cd rem.tmp && $(AR) x "$(REM_LIB)"
else
	for f in store alerts; do \
		$(CC) $(CFLAGS) -I../reminders -c -o rem.tmp/$$f.o ../reminders/$$f.c || exit 1; done
endif
	$(CC) -r -nostdlib -o rem.tmp/all.o rem.tmp/*.o
	$(OBJCOPY) --keep-global-symbol=reminder_alerts_start --keep-global-symbol=reminder_alerts_daemon \
		rem.tmp/all.o $@
	rm -rf rem.tmp

install: g4-calendar
	install -d $(DESTDIR)$(PREFIX)/bin $(DESTDIR)$(PREFIX)/share/applications \
		$(DESTDIR)$(PREFIX)/share/icons/hicolor/scalable/apps
	install -m 755 g4-calendar $(DESTDIR)$(PREFIX)/bin/g4-calendar
	install -m 644 g4-calendar.desktop $(DESTDIR)$(PREFIX)/share/applications/g4-calendar.desktop
	install -m 644 g4-calendar.svg $(DESTDIR)$(PREFIX)/share/icons/hicolor/scalable/apps/g4-calendar.svg

clean:
	rm -rf g4-calendar $(OBJ) reminder-alerts.o rem.tmp kc-client.o

.PHONY: all install clean
