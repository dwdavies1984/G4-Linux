# SPDX-License-Identifier: GPL-2.0-or-later
# perfwin: the performance pass's helper (scripts/perf/measure.sh); xactivity: who keeps
# the X server busy while the desktop is idle; gtkstart: where a GTK app's start-up goes.
CC ?= cc
CFLAGS ?= -O2 -pipe
override CFLAGS += -std=gnu11 -Wall -Wextra

all: perfwin xactivity

perfwin: perfwin.c Makefile
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ perfwin.c -lX11 -lXdamage

xactivity: xactivity.c Makefile
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ xactivity.c -lX11 -lXdamage -lXtst

# Where a small GTK app's start-up goes (not in all: it needs GTK's headers).
gtkstart: gtkstart.c Makefile
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ gtkstart.c $(shell pkg-config --cflags --libs gtk+-3.0 fontconfig pangofc)

clean:
	rm -f perfwin xactivity gtkstart

.PHONY: all clean
