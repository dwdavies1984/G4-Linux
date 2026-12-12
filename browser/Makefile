PREFIX ?= /usr
CC ?= cc
PKG_CONFIG ?= pkg-config
CFLAGS ?= -O2 -pipe
override CFLAGS += -std=gnu11 -Wall -Wextra -Wno-unused-parameter $(shell $(PKG_CONFIG) --cflags webkit2gtk-4.1 gtk+-3.0)
override LDLIBS += $(shell $(PKG_CONFIG) --libs webkit2gtk-4.1 gtk+-3.0)

g4-browser: g4-browser.c
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $< $(LDLIBS)

install: g4-browser
	install -Dm755 g4-browser $(DESTDIR)$(PREFIX)/bin/g4-browser
	install -Dm755 g4-watch $(DESTDIR)$(PREFIX)/bin/g4-watch
	install -Dm644 start.html $(DESTDIR)$(PREFIX)/share/g4-browser/start.html
	install -Dm644 blocklist.json $(DESTDIR)$(PREFIX)/share/g4-browser/blocklist.json
	install -Dm644 g4-browser.desktop $(DESTDIR)$(PREFIX)/share/applications/g4-browser.desktop

clean:
	rm -f g4-browser

.PHONY: install clean
