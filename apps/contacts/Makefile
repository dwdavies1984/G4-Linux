# g4-contacts: G4 Linux's Contacts (GTK 3, libsoup 3, libxml2).
#   make && make DESTDIR=... install
#
# The CardDAV sync and accounts are in ../dav (shared with Calendar; the package's
# tarball carries a copy). LIBSECRET=1 keeps passwords in the keyring (libsecret)
# where one runs; without it they go in a file only you can read.

PREFIX ?= /usr
DESTDIR ?=
CC ?= cc
PKG_CONFIG ?= pkg-config
CFLAGS ?= -O2 -pipe
LDFLAGS ?=
LIBSECRET ?= $(shell $(PKG_CONFIG) --exists libsecret-1 2>/dev/null && echo 1 || echo 0)

PKGS = gtk+-3.0 libsoup-3.0 libxml-2.0
ifeq ($(LIBSECRET),1)
PKGS += libsecret-1
override CFLAGS += -DHAVE_LIBSECRET
endif
override CFLAGS += -std=gnu11 -Wall -Wextra $(shell $(PKG_CONFIG) --cflags $(PKGS))
LDLIBS += $(shell $(PKG_CONFIG) --libs $(PKGS))

SRC = main.c vcard.c store.c window.c card.c prefs.c
DAV = accounts.c http.c sync.c accounts-ui.c
OBJ = $(SRC:.c=.o) $(DAV:%.c=dav-%.o)

all: g4-contacts

g4-contacts: $(OBJ)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(OBJ) $(LDLIBS)

$(SRC:.c=.o): contacts.h ../dav/dav.h Makefile

dav-%.o: ../dav/%.c ../dav/dav.h Makefile
	$(CC) $(CFLAGS) -c -o $@ $<

install: g4-contacts
	install -d $(DESTDIR)$(PREFIX)/bin $(DESTDIR)$(PREFIX)/share/applications \
		$(DESTDIR)$(PREFIX)/share/icons/hicolor/scalable/apps
	install -m 755 g4-contacts $(DESTDIR)$(PREFIX)/bin/g4-contacts
	install -m 644 g4-contacts.desktop $(DESTDIR)$(PREFIX)/share/applications/g4-contacts.desktop
	install -m 644 g4-contacts.svg $(DESTDIR)$(PREFIX)/share/icons/hicolor/scalable/apps/g4-contacts.svg

clean:
	rm -f g4-contacts $(OBJ)

.PHONY: all install clean
