# SPDX-License-Identifier: GPL-2.0-or-later
# g4-dm: G4 Linux's display manager (main.c says how it works). C and PAM; no GTK
# (the login window it runs, g4-login, is g4linux/shell's).
#   make && make DESTDIR=... install

PREFIX ?= /usr
SBINDIR ?= $(PREFIX)/sbin
DESTDIR ?=
CC ?= cc
CFLAGS ?= -O2 -pipe
LDFLAGS ?=

override CFLAGS += -std=gnu11 -Wall -Wextra
LDLIBS += -lpam

SRC = main.c util.c procs.c greeter.c session.c
OBJ = $(SRC:.c=.o)

all: g4-dm

g4-dm: $(OBJ)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(OBJ) $(LDLIBS)

$(OBJ): dm.h Makefile

install: g4-dm
	install -d $(DESTDIR)$(SBINDIR) $(DESTDIR)/etc/pam.d $(DESTDIR)/etc/g4linux
	install -m 755 g4-dm $(DESTDIR)$(SBINDIR)/g4-dm
	install -m 644 g4-dm.pam $(DESTDIR)/etc/pam.d/g4-dm
	install -m 644 g4-dm-autologin.pam $(DESTDIR)/etc/pam.d/g4-dm-autologin
	install -m 644 login.conf $(DESTDIR)/etc/g4linux/login.conf

clean:
	rm -f g4-dm $(OBJ)

.PHONY: all install clean
