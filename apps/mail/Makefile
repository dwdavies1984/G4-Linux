# Mail (g4-mail): G4 Linux's email program.
#   make && make DESTDIR=... install
#   make WEBKIT=0       HTML shown as text, without WebKitGTK
#   make LIBSECRET=1    passwords in the keyring (Secret Service) when one runs
#   make check          the tests that need no server (MIME, encodings, building)
PREFIX ?= /usr
DESTDIR ?=
PKG_CONFIG ?= pkg-config
CC ?= cc
CFLAGS ?= -O2 -pipe
LDFLAGS ?=

WEBKIT ?= $(shell $(PKG_CONFIG) --exists webkit2gtk-4.1 && echo 1 || echo 0)
LIBSECRET ?= 0

BASE = glib-2.0 gio-2.0 sqlite3 openssl libcurl
PKGS = gtk+-3.0 $(BASE)
DEFS =
ifeq ($(WEBKIT),1)
PKGS += webkit2gtk-4.1
DEFS += -DHAVE_WEBKIT
endif
ifeq ($(LIBSECRET),1)
PKGS += libsecret-1
BASE += libsecret-1
DEFS += -DHAVE_LIBSECRET
endif

override CFLAGS += -std=gnu11 -Wall -Wextra $(DEFS) $(shell $(PKG_CONFIG) --cflags $(PKGS))
LDLIBS += $(shell $(PKG_CONFIG) --libs $(PKGS)) -lm

CORE = util.c mime.c build.c tls.c imap.c smtp.c store.c account.c sync.c
# The window isn't written yet (out/park/mail.md): when it is, UI is
#   main.c icons.c window.c viewer.c compose.c prefs.c notify.c
# and "all" builds g4-mail.
UI =
OBJ = $(CORE:.c=.o) $(UI:.c=.o)

all: mail-test

g4-mail: $(OBJ)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(OBJ) $(LDLIBS)

$(OBJ) test.o: mail.h Makefile

# The tests: test.c stands in for the window.
mail-test: $(CORE:.c=.o) test.o
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(CORE:.c=.o) test.o $(LDLIBS)

check: mail-test
	./mail-test mime

install: g4-mail
	install -Dm755 g4-mail $(DESTDIR)$(PREFIX)/bin/g4-mail
	install -Dm644 g4-mail.desktop $(DESTDIR)$(PREFIX)/share/applications/g4-mail.desktop

clean:
	rm -f g4-mail mail-test *.o

.PHONY: all check install clean
