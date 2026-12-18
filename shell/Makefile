# SPDX-License-Identifier: GPL-2.0-or-later
# G4 Linux's menu bar and Dock (g4-shell), login window (g4-login),
# first-login welcome (g4-welcome), App Store (g4-store), and the desktop drawn
# on the graphics chip with its effects (g4-compositor); Energy Saver (g4-power);
# System Information (g4-sysinfo).
PKG_CONFIG ?= pkg-config
CFLAGS ?= -O2
override CFLAGS += -std=gnu11 -Wall -Wextra $(shell $(PKG_CONFIG) --cflags gtk+-3.0 alsa x11 xcomposite xext)
override LDLIBS += $(shell $(PKG_CONFIG) --libs gtk+-3.0 alsa x11 xcomposite xext) -lm

all: g4-shell g4-login g4-welcome g4-store g4-compositor g4-power g4-sysinfo
g4-shell g4-login g4-store: %: %.c glass.h volume.h stats.h notify.h capture.h search.h stacks.h launchpad.h badges.h shortcuts.h hotcorners.h globalmenu.h bluetooth.h btagent.h
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $< $(LDLIBS)
g4-welcome: g4-welcome.c glass.h volume.h
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $< $(LDLIBS) $(shell $(PKG_CONFIG) --libs gl)
g4-compositor: g4-compositor.c
	$(CC) -O2 $(filter-out -std=gnu11,$(CFLAGS)) -std=gnu11 $(LDFLAGS) -o $@ $< $(shell $(PKG_CONFIG) --libs gl x11 xcomposite xdamage xfixes xext cairo) -lm
g4-sysinfo: g4-sysinfo.c
	$(CC) -O2 $(filter-out -std=gnu11,$(CFLAGS)) -std=gnu11 $(LDFLAGS) -o $@ $< $(shell $(PKG_CONFIG) --cflags --libs gtk+-3.0) -lm
g4-power: g4-power.c
	$(CC) -O2 $(filter-out -std=gnu11,$(CFLAGS)) -std=gnu11 $(LDFLAGS) -o $@ $< -lm
clean:
	rm -f g4-shell g4-login g4-welcome g4-store g4-compositor g4-power g4-sysinfo
.PHONY: all clean
# (g4-shell asks RandR which display is the main one, with the menu bar and the Dock.)
g4-shell: override LDLIBS += $(shell $(PKG_CONFIG) --libs xrandr)
