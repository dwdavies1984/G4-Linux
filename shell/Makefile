# G4 Linux's menu bar and Dock (g4-shell), login window (g4-login),
# first-login welcome (g4-welcome) and App Store (g4-store).
PKG_CONFIG ?= pkg-config
CFLAGS ?= -O2
override CFLAGS += -std=gnu11 -Wall -Wextra $(shell $(PKG_CONFIG) --cflags gtk+-3.0 alsa x11)
override LDLIBS += $(shell $(PKG_CONFIG) --libs gtk+-3.0 alsa x11) -lm

all: g4-shell g4-login g4-welcome g4-store
g4-shell g4-login g4-welcome g4-store: %: %.c glass.h
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $< $(LDLIBS)
clean:
	rm -f g4-shell g4-login g4-welcome g4-store
.PHONY: all clean
