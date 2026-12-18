# SPDX-License-Identifier: GPL-2.0-or-later
# g4-archive: G4 Linux's Archive Utility (GTK 3 and libarchive).
#   make && make DESTDIR=... install

PREFIX ?= /usr
DESTDIR ?=
CC ?= cc
PKG_CONFIG ?= pkg-config
CFLAGS ?= -O2 -pipe
LDFLAGS ?=

PKGS = gtk+-3.0 libarchive
ifneq ($(MAKECMDGOALS),clean)
ifneq ($(shell $(PKG_CONFIG) --exists libarchive && echo yes),yes)
$(error libarchive (and its pkg-config file) is needed: app-arch/libarchive, or libarchive-dev)
endif
endif
override CFLAGS += -std=gnu11 -Wall -Wextra $(shell $(PKG_CONFIG) --cflags $(PKGS))
LDLIBS += $(shell $(PKG_CONFIG) --libs $(PKGS))

SRC = main.c jobs.c window.c
OBJ = $(SRC:.c=.o)

all: g4-archive

g4-archive: $(OBJ)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(OBJ) $(LDLIBS)

$(OBJ): arc.h Makefile

install: g4-archive
	install -d $(DESTDIR)$(PREFIX)/bin $(DESTDIR)$(PREFIX)/share/applications
	install -m 755 g4-archive $(DESTDIR)$(PREFIX)/bin/g4-archive
	install -m 644 g4-archive.desktop $(DESTDIR)$(PREFIX)/share/applications/g4-archive.desktop

clean:
	rm -f g4-archive $(OBJ)

.PHONY: all install clean
