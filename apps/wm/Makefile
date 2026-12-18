# SPDX-License-Identifier: GPL-2.0-or-later
# g4-wm: G4 Linux's window manager (Xlib, cairo and pango).
#   make && make DESTDIR=... install

PREFIX ?= /usr
DESTDIR ?=
CC ?= cc
PKG_CONFIG ?= pkg-config
CFLAGS ?= -O2 -pipe
LDFLAGS ?=

PKGS = x11 xext xinerama xrandr xcursor xfixes cairo cairo-xlib pangocairo glib-2.0
override CFLAGS += -std=gnu11 -Wall -Wextra $(shell $(PKG_CONFIG) --cflags $(PKGS))
LDLIBS += $(shell $(PKG_CONFIG) --libs $(PKGS)) -lm

SRC = main.c log.c ewmh.c client.c frame.c stack.c desk.c place.c input.c snap.c reveal.c assist.c apps.c switcher.c forcequit.c look.c
OBJ = $(SRC:.c=.o)

all: g4-wm

g4-wm: $(OBJ)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(OBJ) $(LDLIBS)

$(OBJ): wm.h Makefile

install: g4-wm
	install -d $(DESTDIR)$(PREFIX)/bin
	install -m 755 g4-wm $(DESTDIR)$(PREFIX)/bin/g4-wm

clean:
	rm -f g4-wm $(OBJ)

.PHONY: all install clean
