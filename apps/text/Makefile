# SPDX-License-Identifier: GPL-2.0-or-later
# g4-text: G4 Linux's Text (GTK 3 and GtkSourceView 4).
#   make && make DESTDIR=... install

PREFIX ?= /usr
DESTDIR ?=
CC ?= cc
PKG_CONFIG ?= pkg-config
CFLAGS ?= -O2 -pipe
LDFLAGS ?=

PKGS = gtk+-3.0 gtksourceview-4 x11
override CFLAGS += -std=gnu11 -Wall -Wextra $(shell $(PKG_CONFIG) --cflags $(PKGS))
LDLIBS += $(shell $(PKG_CONFIG) --libs $(PKGS)) -lm

SRC = main.c doc.c settings.c rich.c window.c
OBJ = $(SRC:.c=.o)

all: g4-text

g4-text: $(OBJ)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(OBJ) $(LDLIBS)

$(OBJ): text.h Makefile
window.o: g4menu.h g4glass.h
main.o: linger.h

install: g4-text
	install -d $(DESTDIR)$(PREFIX)/bin $(DESTDIR)$(PREFIX)/share/applications \
		$(DESTDIR)$(PREFIX)/share/gtksourceview-4/styles
	install -m 755 g4-text $(DESTDIR)$(PREFIX)/bin/g4-text
	install -m 644 g4-text.desktop $(DESTDIR)$(PREFIX)/share/applications/g4-text.desktop
	install -m 644 g4linux.xml $(DESTDIR)$(PREFIX)/share/gtksourceview-4/styles/g4linux.xml
	install -m 644 g4linux-dark.xml $(DESTDIR)$(PREFIX)/share/gtksourceview-4/styles/g4linux-dark.xml

clean:
	rm -f g4-text $(OBJ)

.PHONY: all install clean
