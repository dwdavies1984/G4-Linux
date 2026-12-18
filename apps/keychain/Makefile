# SPDX-License-Identifier: GPL-2.0-or-later
# G4 Linux's login keychain (docs/park/keychain.md): g4-keychaind, the session's service
# (OpenSSL, SQLite, GLib), and g4-keychain, its command. kc-client.c and kc-client.h are
# the client the programs build in (plain C).
#   make && make DESTDIR=... install

PREFIX ?= /usr
BINDIR ?= $(PREFIX)/bin
LIBEXECDIR ?= $(PREFIX)/libexec
INCLUDEDIR ?= $(PREFIX)/include
DATADIR ?= $(PREFIX)/share
DESTDIR ?=
CC ?= cc
PKG_CONFIG ?= pkg-config
CFLAGS ?= -O2 -pipe
LDFLAGS ?=

override CFLAGS += -std=gnu11 -Wall -Wextra
D_CFLAGS := $(shell $(PKG_CONFIG) --cflags libcrypto sqlite3 glib-2.0)
D_LIBS := $(shell $(PKG_CONFIG) --libs libcrypto sqlite3 glib-2.0)

all: g4-keychaind g4-keychain

g4-keychaind: keychaind.o crypto.o store.o
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $^ $(D_LIBS)

keychaind.o crypto.o store.o: %.o: %.c kc.h Makefile
	$(CC) $(CFLAGS) $(D_CFLAGS) -c -o $@ $<

g4-keychain: g4-keychain.c kc-client.c kc-client.h Makefile
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ g4-keychain.c kc-client.c

install: all
	install -d $(DESTDIR)$(BINDIR) $(DESTDIR)$(LIBEXECDIR) $(DESTDIR)$(DATADIR)/g4linux/keychain
	install -m 755 g4-keychaind $(DESTDIR)$(LIBEXECDIR)/g4-keychaind
	install -m 755 g4-keychain $(DESTDIR)$(BINDIR)/g4-keychain
	# (the client's source, for the programs that build it in)
	install -m 644 kc-client.c kc-client.h $(DESTDIR)$(DATADIR)/g4linux/keychain/

clean:
	rm -f g4-keychaind g4-keychain *.o

.PHONY: all install clean
