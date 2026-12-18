# SPDX-License-Identifier: GPL-2.0-or-later
# Install G4 Linux (g4-installer: the live CD's installer, a face on installer/g4-install)
# and the Setup Assistant (g4-setup-assistant: before the first login, and after the
# welcome film), with what starts the assistant before the login window. GTK 3 only.
#   make && make DESTDIR=... install

PREFIX ?= /usr
BINDIR ?= $(PREFIX)/bin
LIBEXECDIR ?= $(PREFIX)/libexec/g4linux
DATADIR ?= $(PREFIX)/share/g4linux
DESTDIR ?=
CC ?= cc
PKG_CONFIG ?= pkg-config
CFLAGS ?= -O2 -pipe
LDFLAGS ?=
WARN = -std=gnu11 -Wall -Wextra

GTK_CFLAGS := $(shell $(PKG_CONFIG) --cflags gtk+-3.0 x11)
GTK_LIBS := $(shell $(PKG_CONFIG) --libs gtk+-3.0 x11) -lm

all: g4-installer g4-setup-assistant

%.o: %.c setup-ui.h Makefile
	$(CC) $(WARN) $(CFLAGS) $(CPPFLAGS) $(GTK_CFLAGS) -c -o $@ $<

g4-installer: installer.o setup-ui.o
	$(CC) $(WARN) $(CFLAGS) $(LDFLAGS) -o $@ $^ $(GTK_LIBS)

g4-setup-assistant: assistant.o setup-ui.o
	$(CC) $(WARN) $(CFLAGS) $(LDFLAGS) -o $@ $^ $(GTK_LIBS)

install: all
	install -d $(DESTDIR)$(BINDIR) $(DESTDIR)$(LIBEXECDIR) $(DESTDIR)$(DATADIR)/setup \
		$(DESTDIR)$(PREFIX)/share/applications
	install -m 755 g4-installer $(DESTDIR)$(BINDIR)/g4-installer
	install -m 755 g4-setup-assistant $(DESTDIR)$(LIBEXECDIR)/g4-setup-assistant
	install -m 755 g4-setup-session $(DESTDIR)$(LIBEXECDIR)/g4-setup-session
	install -m 644 COPYING $(DESTDIR)$(DATADIR)/setup/COPYING
	install -m 644 "Install G4 Linux.desktop" "$(DESTDIR)$(PREFIX)/share/applications/g4-installer.desktop"
	# (the service: the ebuild's newinitd g4-setup-assistant.initd g4-setup-assistant)

clean:
	rm -f g4-installer g4-setup-assistant *.o

.PHONY: all install clean
