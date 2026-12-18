# SPDX-License-Identifier: GPL-2.0-or-later
# System Settings (g4-settings), the part that applies its settings at each login
# (g4-settingsd) and the helper for what needs root (g4-settings-helper).
#   make && make DESTDIR=... install
# The polkit policy names the helper at /usr/libexec/g4-settings-helper: keep
# PREFIX=/usr and LIBEXECDIR=/usr/libexec for an installed system.

PREFIX ?= /usr
LIBEXECDIR ?= $(PREFIX)/libexec
LIBDIR ?= $(PREFIX)/lib
GTK_MODULE_DIR = $(LIBDIR)/gtk-3.0/modules
DESTDIR ?=
CC ?= cc
PKG_CONFIG ?= pkg-config
CFLAGS ?= -O2 -pipe
LDFLAGS ?=
# Kept apart from CFLAGS, so a CFLAGS given on the command line keeps them.
WARN = -std=gnu11 -Wall -Wextra
PRINTERS_DIR = $(LIBDIR)/g4-settings
DEFS = -DHELPER='"$(LIBEXECDIR)/g4-settings-helper"' -DSETTINGSD='"$(LIBEXECDIR)/g4-settingsd"' \
	-DGTK_MODULE='"$(GTK_MODULE_DIR)/libg4-appearance.so"' -DPRINTERS_MODULE='"$(PRINTERS_DIR)/g4-settings-printers.so"'

# (gmodule-export: the Printers & Scanners module uses the window's own parts, ui.c's and util.c's)
APP_PKGS = gtk+-3.0 alsa x11 xrandr xi xkbfile gmodule-export-2.0
DAEMON_PKGS = glib-2.0 gio-2.0 x11 xrandr xi xkbfile
APP_CFLAGS := $(shell $(PKG_CONFIG) --cflags $(APP_PKGS))
APP_LIBS := $(shell $(PKG_CONFIG) --libs $(APP_PKGS)) -lutil -lm
DAEMON_LIBS := $(shell $(PKG_CONFIG) --libs $(DAEMON_PKGS)) -lm

# The login keychain's client (g4linux/keychain): from the source tree, or as installed.
# Without it, a password change leaves the keychain to offer an update at the next login.
KC_DIR ?= $(firstword $(wildcard ../keychain /usr/share/g4linux/keychain))
ifneq ($(KC_DIR),)
KC_OBJ = kc-client.o
DEFS += -DHAVE_KEYCHAIN -I$(KC_DIR)
endif

SHARED = apply.c kv.c appearance.c
APP_SRC = main.c ui.c util.c passwd.c pane-general.c pane-desktop.c pane-displays.c pane-sound.c pane-input.c \
	pane-energy.c pane-lock.c pane-users.c pane-wifi.c pane-bluetooth.c pane-datetime.c pane-update.c printers-module.c
APP_OBJ = $(APP_SRC:.c=.o)
SHARED_OBJ = $(SHARED:.c=.o)

# Printers & Scanners, with CUPS's library (cups.pc), when CUPS is there to build it with.
PRINTERS ?= $(shell $(PKG_CONFIG) --exists cups && echo g4-settings-printers.so)

all: g4-settings g4-settingsd g4-settings-helper libg4-appearance.so $(PRINTERS)

$(APP_OBJ) $(SHARED_OBJ) settingsd.o: %.o: %.c settings.h apply.h kv.h volume.h appearance.h btagent.h Makefile
	$(CC) $(WARN) $(CFLAGS) $(CPPFLAGS) $(DEFS) $(APP_CFLAGS) -c -o $@ $<

g4-settings: $(APP_OBJ) $(SHARED_OBJ) $(KC_OBJ)
	$(CC) $(WARN) $(CFLAGS) $(LDFLAGS) -o $@ $(APP_OBJ) $(SHARED_OBJ) $(KC_OBJ) $(APP_LIBS)

kc-client.o: $(KC_DIR)/kc-client.c $(KC_DIR)/kc-client.h
	$(CC) $(WARN) $(CFLAGS) $(CPPFLAGS) -c -o $@ $<

g4-settingsd: settingsd.o $(SHARED_OBJ)
	$(CC) $(WARN) $(CFLAGS) $(LDFLAGS) -o $@ settingsd.o $(SHARED_OBJ) $(DAEMON_LIBS)

# The GTK 3 module every GTK program loads (Gtk/Modules): a Light/Dark switch without reading the theme again.
libg4-appearance.so: appearance-module.c Makefile
	$(CC) $(WARN) $(CFLAGS) $(CPPFLAGS) -fPIC -shared $(LDFLAGS) -o $@ appearance-module.c \
		$(shell $(PKG_CONFIG) --cflags --libs gtk+-3.0)

# Printers & Scanners: a module the window loads the first time the pane is opened (printers-module.c).
g4-settings-printers.so: pane-printers.c settings.h kv.h Makefile
	$(CC) $(WARN) $(CFLAGS) $(CPPFLAGS) $(DEFS) -fPIC -shared $(LDFLAGS) -o $@ pane-printers.c \
		$(shell $(PKG_CONFIG) --cflags --libs gtk+-3.0 gmodule-2.0 cups)

# libc only: nothing more runs as root than must.
g4-settings-helper: helper.c Makefile
	$(CC) $(WARN) $(CFLAGS) $(CPPFLAGS) $(LDFLAGS) -o $@ helper.c

# A helper that acts inside TEST_ROOT, with stand-ins for the programs it runs: for
# the tests, never for installing.
TEST_ROOT ?= /tmp/g4-settings-test/root
test-helper: helper.c Makefile
	$(CC) $(WARN) $(CFLAGS) -DROOT='"$(TEST_ROOT)"' -DFIRST_UID=500 -DG4_SETUP='"$(TEST_ROOT)/bin/g4-setup"' \
		-DUSERMOD='"$(TEST_ROOT)/bin/usermod"' -DRC_SERVICE='"$(TEST_ROOT)/bin/rc-service"' \
		-DRC_UPDATE='"$(TEST_ROOT)/bin/rc-update"' -DLPADMIN='"$(TEST_ROOT)/bin/lpadmin"' \
		-DCUPSENABLE='"$(TEST_ROOT)/bin/cupsenable"' -DCUPSDISABLE='"$(TEST_ROOT)/bin/cupsdisable"' \
		-o g4-settings-helper-test helper.c

install: all
	install -d $(DESTDIR)$(PREFIX)/bin $(DESTDIR)$(LIBEXECDIR) $(DESTDIR)$(PREFIX)/share/applications \
		$(DESTDIR)$(PREFIX)/share/polkit-1/actions
	install -m 755 g4-settings $(DESTDIR)$(PREFIX)/bin/g4-settings
	install -m 755 g4-settingsd $(DESTDIR)$(LIBEXECDIR)/g4-settingsd
	install -m 755 g4-settings-helper $(DESTDIR)$(LIBEXECDIR)/g4-settings-helper
	install -d $(DESTDIR)$(GTK_MODULE_DIR)
	install -m 755 libg4-appearance.so $(DESTDIR)$(GTK_MODULE_DIR)/libg4-appearance.so
	if [ -n "$(PRINTERS)" ]; then install -d $(DESTDIR)$(PRINTERS_DIR) && \
		install -m 755 g4-settings-printers.so $(DESTDIR)$(PRINTERS_DIR)/g4-settings-printers.so; fi
	install -m 644 g4-settings.desktop $(DESTDIR)$(PREFIX)/share/applications/g4-settings.desktop
	install -m 644 org.g4linux.settings.policy $(DESTDIR)$(PREFIX)/share/polkit-1/actions/org.g4linux.settings.policy
	install -d $(DESTDIR)/etc/cron.daily
	install -m 755 g4-auto-update.cron $(DESTDIR)/etc/cron.daily/g4-auto-update

clean:
	rm -f g4-settings g4-settingsd g4-settings-helper g4-settings-helper-test libg4-appearance.so \
		g4-settings-printers.so *.o

.PHONY: all install clean test-helper
