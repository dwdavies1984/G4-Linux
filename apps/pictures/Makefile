# g4-pictures: G4 Linux's picture viewer (GTK 3, GdkPixbuf and libexif).
#   make && make DESTDIR=... install

PREFIX ?= /usr
DESTDIR ?=
CC ?= cc
PKG_CONFIG ?= pkg-config
CFLAGS ?= -O2 -pipe
LDFLAGS ?=

PKGS = gtk+-3.0 libexif
override CFLAGS += -std=gnu11 -Wall -Wextra $(shell $(PKG_CONFIG) --cflags $(PKGS))
LDLIBS += $(shell $(PKG_CONFIG) --libs $(PKGS)) -lm

SRC = main.c loader.c view.c window.c
OBJ = $(SRC:.c=.o)

all: g4-pictures

g4-pictures: $(OBJ)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(OBJ) $(LDLIBS)

$(OBJ): pictures.h Makefile

install: g4-pictures
	install -d $(DESTDIR)$(PREFIX)/bin $(DESTDIR)$(PREFIX)/share/applications
	install -m 755 g4-pictures $(DESTDIR)$(PREFIX)/bin/g4-pictures
	install -m 644 g4-pictures.desktop $(DESTDIR)$(PREFIX)/share/applications/g4-pictures.desktop

clean:
	rm -f g4-pictures $(OBJ)

.PHONY: all install clean
