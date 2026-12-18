# SPDX-License-Identifier: GPL-2.0-or-later
# g4-polkit-agent: G4 Linux's password prompt for administrators' tasks (polkit), and
# g4-polkit-dialog, its window: the agent (GLib and polkit-agent-1, no GTK) runs all
# session; the dialog (GTK) only while someone is being asked.
#   make && make DESTDIR=... install

PREFIX ?= /usr
LIBEXECDIR ?= $(PREFIX)/libexec
DESTDIR ?=
CC ?= cc
PKG_CONFIG ?= pkg-config
CFLAGS ?= -O2 -pipe
LDFLAGS ?=

override CFLAGS += -std=gnu11 -Wall -Wextra

all: g4-polkit-agent g4-polkit-dialog

# The agent finds its window where it is installed, not through PATH.
g4-polkit-agent: g4-polkit-agent.c talk.h Makefile
	$(CC) $(CFLAGS) $(shell $(PKG_CONFIG) --cflags polkit-agent-1) -DDIALOG='"$(LIBEXECDIR)/g4-polkit-dialog"' \
		$(LDFLAGS) -o $@ g4-polkit-agent.c $(shell $(PKG_CONFIG) --libs polkit-agent-1)

g4-polkit-dialog: g4-polkit-dialog.c talk.h Makefile
	$(CC) $(CFLAGS) $(shell $(PKG_CONFIG) --cflags gtk+-3.0) $(LDFLAGS) -o $@ g4-polkit-dialog.c \
		$(shell $(PKG_CONFIG) --libs gtk+-3.0) -lm

install: all
	install -d $(DESTDIR)$(LIBEXECDIR)
	install -m 755 g4-polkit-agent $(DESTDIR)$(LIBEXECDIR)/g4-polkit-agent
	install -m 755 g4-polkit-dialog $(DESTDIR)$(LIBEXECDIR)/g4-polkit-dialog

clean:
	rm -f g4-polkit-agent g4-polkit-dialog

.PHONY: all install clean
