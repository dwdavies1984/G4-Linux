# SPDX-License-Identifier: GPL-2.0-or-later
# Passwords (g4-passwords): G4 Linux's Keychain Access (main.c says what it does). GTK 3,
# and the login keychain's client (g4linux/keychain), built in.
#   make && make DESTDIR=... install

PREFIX ?= /usr
DESTDIR ?=
CC ?= cc
PKG_CONFIG ?= pkg-config
CFLAGS ?= -O2 -pipe
LDFLAGS ?=
KC_DIR ?= $(firstword $(wildcard ../keychain /usr/share/g4linux/keychain))

override CFLAGS += -std=gnu11 -Wall -Wextra -I$(KC_DIR) $(shell $(PKG_CONFIG) --cflags gtk+-3.0)
LDLIBS += $(shell $(PKG_CONFIG) --libs gtk+-3.0)

all: g4-passwords

g4-passwords: main.o kc-client.o
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ main.o kc-client.o $(LDLIBS)

main.o: main.c $(KC_DIR)/kc-client.h Makefile
	$(CC) $(CFLAGS) -c -o $@ $<

kc-client.o: $(KC_DIR)/kc-client.c $(KC_DIR)/kc-client.h
	$(CC) $(CFLAGS) -c -o $@ $<

install: g4-passwords
	install -Dm755 g4-passwords $(DESTDIR)$(PREFIX)/bin/g4-passwords
	install -Dm644 g4-passwords.desktop $(DESTDIR)$(PREFIX)/share/applications/g4-passwords.desktop
	install -Dm644 g4-passwords.svg $(DESTDIR)$(PREFIX)/share/icons/hicolor/scalable/apps/g4-passwords.svg

clean:
	rm -f g4-passwords *.o

.PHONY: all install clean
