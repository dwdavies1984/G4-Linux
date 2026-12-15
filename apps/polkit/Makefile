# g4-polkit-agent: G4 Linux's password prompt for administrators' tasks (polkit).
#   make && make DESTDIR=... install

PREFIX ?= /usr
LIBEXECDIR ?= $(PREFIX)/libexec
DESTDIR ?=
CC ?= cc
PKG_CONFIG ?= pkg-config
CFLAGS ?= -O2 -pipe
LDFLAGS ?=

PKGS = gtk+-3.0 polkit-agent-1
override CFLAGS += -std=gnu11 -Wall -Wextra $(shell $(PKG_CONFIG) --cflags $(PKGS))
LDLIBS += $(shell $(PKG_CONFIG) --libs $(PKGS)) -lm

all: g4-polkit-agent

g4-polkit-agent: g4-polkit-agent.c Makefile
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ g4-polkit-agent.c $(LDLIBS)

install: g4-polkit-agent
	install -d $(DESTDIR)$(LIBEXECDIR)
	install -m 755 g4-polkit-agent $(DESTDIR)$(LIBEXECDIR)/g4-polkit-agent

clean:
	rm -f g4-polkit-agent

.PHONY: all install clean
