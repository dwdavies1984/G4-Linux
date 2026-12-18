# SPDX-License-Identifier: GPL-2.0-or-later
# g4-calculator: G4 Linux's Calculator (GTK 3; decimal sums with GCC's _Decimal128).
#   make && make DESTDIR=... install

PREFIX ?= /usr
DESTDIR ?=
CC ?= cc
PKG_CONFIG ?= pkg-config
CFLAGS ?= -O2 -pipe
LDFLAGS ?=

PKGS = gtk+-3.0
override CFLAGS += -std=gnu11 -Wall -Wextra $(shell $(PKG_CONFIG) --cflags $(PKGS))
LDLIBS += $(shell $(PKG_CONFIG) --libs $(PKGS)) -lm

SRC = main.c number.c engine.c window.c tape.c
OBJ = $(SRC:.c=.o)

all: g4-calculator

g4-calculator: $(OBJ)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(OBJ) $(LDLIBS)

$(OBJ): calculator.h Makefile
main.o: linger.h

check: g4-calculator
	./g4-calculator --self-test

install: g4-calculator
	install -d $(DESTDIR)$(PREFIX)/bin $(DESTDIR)$(PREFIX)/share/applications
	install -m 755 g4-calculator $(DESTDIR)$(PREFIX)/bin/g4-calculator
	install -m 644 g4-calculator.desktop $(DESTDIR)$(PREFIX)/share/applications/g4-calculator.desktop

clean:
	rm -f g4-calculator $(OBJ)

.PHONY: all check install clean
