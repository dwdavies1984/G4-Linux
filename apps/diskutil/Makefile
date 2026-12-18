# SPDX-License-Identifier: GPL-2.0-or-later
# Disk Utility (g4-diskutil) and its root helper (g4-diskutil-helper).
#   make && make DESTDIR=... install
# The polkit policy names the helper at /usr/libexec/g4-diskutil-helper: keep
# PREFIX=/usr and LIBEXECDIR=/usr/libexec for an installed system.

PREFIX ?= /usr
LIBEXECDIR ?= $(PREFIX)/libexec
DESTDIR ?=
CC ?= cc
PKG_CONFIG ?= pkg-config
CFLAGS ?= -O2 -pipe
LDFLAGS ?=
# Kept apart from CFLAGS, so a CFLAGS given on the command line keeps them.
WARN = -std=gnu11 -Wall -Wextra
DEFS = -DHELPER='"$(LIBEXECDIR)/g4-diskutil-helper"'

PKGS = gtk+-3.0 udisks2 gio-unix-2.0
PKG_CFLAGS := $(shell $(PKG_CONFIG) --cflags $(PKGS))
PKG_LIBS := $(shell $(PKG_CONFIG) --libs $(PKGS))

SRC = main.c model.c draw.c window.c sheet.c run.c erase.c partition.c firstaid.c burn.c restore.c image.c
OBJ = $(SRC:.c=.o)

all: g4-diskutil g4-diskutil-helper

$(OBJ): %.o: %.c diskutil.h Makefile
	$(CC) $(WARN) $(CFLAGS) $(CPPFLAGS) $(DEFS) $(PKG_CFLAGS) -c -o $@ $<

g4-diskutil: $(OBJ)
	$(CC) $(WARN) $(CFLAGS) $(LDFLAGS) -o $@ $(OBJ) $(PKG_LIBS) -lm

# libc only: nothing more runs as root than must.
g4-diskutil-helper: helper.c Makefile
	$(CC) $(WARN) $(CFLAGS) $(CPPFLAGS) $(LDFLAGS) -o $@ helper.c

# Test builds, for scripts/tests/diskutil-app.sh only, never for installing: the app
# shows loop devices on files in TEST_DIR as USB sticks (and a file there as a disc
# drive), and the helper writes to those, and to nothing else that isn't removable.
TEST_DIR ?= /tmp/g4du/sticks
TEST_OBJ = $(SRC:%.c=test-%.o)
test: g4-diskutil-test g4-diskutil-helper-test

$(TEST_OBJ): test-%.o: %.c diskutil.h Makefile
	$(CC) $(WARN) $(CFLAGS) $(CPPFLAGS) $(DEFS) -DTEST_HOOKS $(PKG_CFLAGS) -c -o $@ $<

g4-diskutil-test: $(TEST_OBJ)
	$(CC) $(WARN) $(CFLAGS) $(LDFLAGS) -o $@ $(TEST_OBJ) $(PKG_LIBS) -lm

g4-diskutil-helper-test: helper.c Makefile
	$(CC) $(WARN) $(CFLAGS) -DTEST_DIR='"$(TEST_DIR)"' -o $@ helper.c

install: all
	install -d $(DESTDIR)$(PREFIX)/bin $(DESTDIR)$(LIBEXECDIR) $(DESTDIR)$(PREFIX)/share/applications \
		$(DESTDIR)$(PREFIX)/share/polkit-1/actions $(DESTDIR)$(PREFIX)/share/icons/hicolor/128x128/apps
	install -m 755 g4-diskutil $(DESTDIR)$(PREFIX)/bin/g4-diskutil
	install -m 755 g4-diskutil-helper $(DESTDIR)$(LIBEXECDIR)/g4-diskutil-helper
	install -m 644 g4-diskutil.desktop $(DESTDIR)$(PREFIX)/share/applications/g4-diskutil.desktop
	install -m 644 org.g4linux.diskutil.policy $(DESTDIR)$(PREFIX)/share/polkit-1/actions/org.g4linux.diskutil.policy
	install -m 644 g4-diskutil.png $(DESTDIR)$(PREFIX)/share/icons/hicolor/128x128/apps/g4-diskutil.png

clean:
	rm -f g4-diskutil g4-diskutil-helper g4-diskutil-test g4-diskutil-helper-test *.o

.PHONY: all test install clean
