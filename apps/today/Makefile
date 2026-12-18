# SPDX-License-Identifier: GPL-2.0-or-later
# g4-today: Notification Center's Today view (GTK 3, libical, libsoup 3, json-glib).
#   make && make DESTDIR=... install

PREFIX ?= /usr
DESTDIR ?=
CC ?= cc
PKG_CONFIG ?= pkg-config
CFLAGS ?= -O2 -pipe
LDFLAGS ?=

PKGS = gtk+-3.0 libical libsoup-3.0 json-glib-1.0
override CFLAGS += -std=gnu11 -Wall -Wextra -DG_LOG_DOMAIN=\"g4-today\" $(shell $(PKG_CONFIG) --cflags $(PKGS))
LDLIBS += $(shell $(PKG_CONFIG) --libs $(PKGS)) -lm

SRC = main.c panel.c glass.c widgets.c weather.c notes.c places.c settings.c data.c
OBJ = $(SRC:.c=.o)

all: g4-today

g4-today: $(OBJ)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(OBJ) $(LDLIBS)

$(OBJ): today.h Makefile

install: g4-today
	install -d $(DESTDIR)$(PREFIX)/bin
	install -m 755 g4-today $(DESTDIR)$(PREFIX)/bin/g4-today

clean:
	rm -f g4-today $(OBJ)

.PHONY: all install clean
