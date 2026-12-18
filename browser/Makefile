# SPDX-License-Identifier: GPL-2.0-or-later
PREFIX ?= /usr
CC ?= cc
PKG_CONFIG ?= pkg-config
CFLAGS ?= -O2 -pipe
# (libxml2 for Reader: Calendar and Contacts use it too, and WebKit itself)
override CFLAGS += -std=gnu11 -Wall -Wextra -Wno-unused-parameter $(shell $(PKG_CONFIG) --cflags webkit2gtk-4.1 gtk+-3.0 libsoup-3.0 libxml-2.0)
override LDLIBS += $(shell $(PKG_CONFIG) --libs webkit2gtk-4.1 gtk+-3.0 libsoup-3.0 libxml-2.0) -lm

# The blocker's lists (scripts/browser/make-blocklist.py makes them).
LISTS := $(sort $(wildcard blocklist/g4-*.json))

all: g4-browser filters

g4-browser: g4-browser.c reader.c reader.h
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ g4-browser.c reader.c $(LDLIBS)

compile-blocklists: compile-blocklists.c
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $< $(LDLIBS)

# The lists in WebKit's compiled form, which is in the CPU's byte order: made on the kind
# of machine they're for (for a G4, in the PowerPC build root), never copied across.
filters: compile-blocklists $(LISTS) blocklist/SOURCES
	rm -rf filters.tmp
	./compile-blocklists filters.tmp $(LISTS)
	for l in $(LISTS); do basename $$l .json; done > filters.tmp/lists
	cp blocklist/SOURCES filters.tmp/SOURCES
	rm -rf filters && mv filters.tmp filters

install: g4-browser filters
	install -Dm755 g4-browser $(DESTDIR)$(PREFIX)/bin/g4-browser
	install -Dm755 g4-watch $(DESTDIR)$(PREFIX)/bin/g4-watch
	install -Dm644 start.html $(DESTDIR)$(PREFIX)/share/g4-browser/start.html
	install -d $(DESTDIR)$(PREFIX)/share/g4-browser/filters
	install -m644 filters/* $(DESTDIR)$(PREFIX)/share/g4-browser/filters/
	install -Dm644 blocklist/LICENSE $(DESTDIR)$(PREFIX)/share/g4-browser/filters/LICENSE
	install -Dm644 g4-browser.desktop $(DESTDIR)$(PREFIX)/share/applications/g4-browser.desktop

clean:
	rm -rf g4-browser compile-blocklists filters filters.tmp

.PHONY: all install clean
