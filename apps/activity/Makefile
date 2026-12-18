# SPDX-License-Identifier: GPL-2.0-or-later
# g4-activity: G4 Linux's Activity Monitor (GTK 3); g4-activity-signal, the helper
# that quits another user's process through pkexec; and g4-activity-altivec, which counts
# AltiVec's work with the processor's counters (the package gives it CAP_PERFMON).
#   make && make DESTDIR=... install

PREFIX ?= /usr
DESTDIR ?=
CC ?= cc
PKG_CONFIG ?= pkg-config
CFLAGS ?= -O2 -pipe
LDFLAGS ?=

PKGS = gtk+-3.0
override CFLAGS += -std=gnu11 -Wall -Wextra
HELPER = $(PREFIX)/libexec/g4linux/g4-activity-signal
ALTIVEC = $(PREFIX)/libexec/g4linux/g4-activity-altivec

SRC = main.c procs.c system.c window.c cell.c panels.c inspect.c quit.c altivec.c
OBJ = $(SRC:.c=.o)

all: g4-activity g4-activity-signal g4-activity-altivec

g4-activity: $(OBJ)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(OBJ) $(shell $(PKG_CONFIG) --libs $(PKGS)) -lm

$(OBJ): %.o: %.c activity.h Makefile
	$(CC) $(CFLAGS) $(shell $(PKG_CONFIG) --cflags $(PKGS)) -DACT_HELPER='"$(HELPER)"' -DACT_ALTIVEC='"$(ALTIVEC)"' -c -o $@ $<

quit.o: pidsig.h

# The helper runs as root: plain C, nothing but the C library.
g4-activity-signal: g4-activity-signal.c pidsig.h Makefile
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ g4-activity-signal.c

# The same for the counter helper: it holds CAP_PERFMON until its counters are open.
g4-activity-altivec: g4-activity-altivec.c Makefile
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ g4-activity-altivec.c

install: all
	install -d $(DESTDIR)$(PREFIX)/bin $(DESTDIR)$(PREFIX)/libexec/g4linux \
		$(DESTDIR)$(PREFIX)/share/applications $(DESTDIR)$(PREFIX)/share/polkit-1/actions
	install -m 755 g4-activity $(DESTDIR)$(PREFIX)/bin/g4-activity
	install -m 755 g4-activity-signal $(DESTDIR)$(HELPER)
	install -m 755 g4-activity-altivec $(DESTDIR)$(ALTIVEC)
	install -m 644 g4-activity.desktop $(DESTDIR)$(PREFIX)/share/applications/g4-activity.desktop
	install -m 644 org.g4linux.activity.policy $(DESTDIR)$(PREFIX)/share/polkit-1/actions/org.g4linux.activity.policy

clean:
	rm -f g4-activity g4-activity-signal g4-activity-altivec $(OBJ)

.PHONY: all install clean
