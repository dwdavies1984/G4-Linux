# SPDX-License-Identifier: GPL-2.0-or-later
# g4-reminders: G4 Linux's Reminders (GTK 3 and libical), and its alerts as a small
# library (libg4reminders.a, pkg-config g4-reminders) for a daemon that gives them
# for it, such as Calendar's.
#   make && make DESTDIR=... install

PREFIX ?= /usr
LIBDIR ?= $(PREFIX)/lib
DESTDIR ?=
CC ?= cc
AR ?= ar
PKG_CONFIG ?= pkg-config
CFLAGS ?= -O2 -pipe
LDFLAGS ?=

PKGS = gtk+-3.0 libical x11
override CFLAGS += -std=gnu11 -Wall -Wextra $(shell $(PKG_CONFIG) --cflags $(PKGS))
LDLIBS += $(shell $(PKG_CONFIG) --libs $(PKGS))

LIB_SRC = store.c alerts.c
SRC = main.c window.c
LIB_OBJ = $(LIB_SRC:.c=.o)
OBJ = $(SRC:.c=.o)

all: g4-reminders libg4reminders.a g4-reminders.pc

g4-reminders: $(OBJ) libg4reminders.a
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(OBJ) libg4reminders.a $(LDLIBS)

libg4reminders.a: $(LIB_OBJ)
	rm -f $@
	$(AR) rcs $@ $(LIB_OBJ)

$(OBJ) $(LIB_OBJ): reminders.h reminder-alerts.h Makefile

g4-reminders.pc: Makefile
	printf '%s\n' 'prefix=$(PREFIX)' 'libdir=$(LIBDIR)' 'includedir=$${prefix}/include/g4linux' '' \
		'Name: g4-reminders' 'Description: The alerts of G4 Linux reminders, for a daemon to give' \
		'Version: 1.0' 'Requires: gio-2.0 libical' 'Libs: -L$${libdir}/g4linux -lg4reminders' \
		'Cflags: -I$${includedir}' > $@

install: all
	install -d $(DESTDIR)$(PREFIX)/bin $(DESTDIR)$(PREFIX)/share/applications \
		$(DESTDIR)$(PREFIX)/share/icons/hicolor/128x128/apps $(DESTDIR)$(LIBDIR)/g4linux \
		$(DESTDIR)$(LIBDIR)/pkgconfig $(DESTDIR)$(PREFIX)/include/g4linux
	install -m 755 g4-reminders $(DESTDIR)$(PREFIX)/bin/g4-reminders
	install -m 644 g4-reminders.desktop $(DESTDIR)$(PREFIX)/share/applications/g4-reminders.desktop
	install -m 644 g4-reminders.png $(DESTDIR)$(PREFIX)/share/icons/hicolor/128x128/apps/g4-reminders.png
	install -m 644 libg4reminders.a $(DESTDIR)$(LIBDIR)/g4linux/libg4reminders.a
	install -m 644 g4-reminders.pc $(DESTDIR)$(LIBDIR)/pkgconfig/g4-reminders.pc
	install -m 644 reminder-alerts.h $(DESTDIR)$(PREFIX)/include/g4linux/reminder-alerts.h

clean:
	rm -f g4-reminders libg4reminders.a g4-reminders.pc $(OBJ) $(LIB_OBJ)

.PHONY: all install clean
