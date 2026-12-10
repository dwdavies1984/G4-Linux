# G4 Linux's menu bar and Dock (g4-shell), login window (g4-login) and
# first-login welcome (g4-welcome).
PKG_CONFIG ?= pkg-config
CFLAGS ?= -O2
override CFLAGS += -std=gnu11 -Wall -Wextra $(shell $(PKG_CONFIG) --cflags gtk+-3.0 alsa x11)
override LDLIBS += $(shell $(PKG_CONFIG) --libs gtk+-3.0 alsa x11) -lm

all: g4-shell g4-login g4-welcome
g4-shell g4-login g4-welcome: %: %.c glass.h
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $< $(LDLIBS)
clean:
	rm -f g4-shell g4-login g4-welcome
.PHONY: all clean
