# Radio (g4-radio), from the App Store.
PKG_CONFIG ?= pkg-config
CFLAGS ?= -O2
PKGS = gtk+-3.0 gstreamer-1.0 json-glib-1.0 libsoup-3.0
override CFLAGS += -std=gnu11 -Wall -Wextra $(shell $(PKG_CONFIG) --cflags $(PKGS))
override LDLIBS += $(shell $(PKG_CONFIG) --libs $(PKGS))

all: g4-radio
g4-radio: g4-radio.c
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $< $(LDLIBS)
clean:
	rm -f g4-radio
.PHONY: all clean
