PREFIX ?= /usr
CC ?= cc
PKG_CONFIG ?= pkg-config
CFLAGS ?= -O2 -pipe
override CFLAGS += -std=gnu11 -Wall -Wextra -Wno-unused-parameter $(shell $(PKG_CONFIG) --cflags webkit2gtk-4.1 gtk+-3.0)
override LDLIBS += $(shell $(PKG_CONFIG) --libs webkit2gtk-4.1 gtk+-3.0)

velocity-browser: velocity-browser.c
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $< $(LDLIBS)

install: velocity-browser
	install -Dm755 velocity-browser $(DESTDIR)$(PREFIX)/bin/velocity-browser
	install -Dm644 start.html $(DESTDIR)$(PREFIX)/share/velocity-browser/start.html
	install -Dm644 blocklist.json $(DESTDIR)$(PREFIX)/share/velocity-browser/blocklist.json
	install -Dm644 velocity-browser.desktop $(DESTDIR)$(PREFIX)/share/applications/velocity-browser.desktop

clean:
	rm -f velocity-browser

.PHONY: install clean
