# Mail (g4-mail): G4 Linux's email program.
#   make && make DESTDIR=... install
#   make WEBKIT=0       HTML shown as text, without WebKitGTK
#                       (with it, HTML is shown by g4-mail-web.so, in LIBDIR/g4-mail, which
#                       Mail loads the first time it needs it: Mail itself doesn't link
#                       WebKit, so it starts without loading it)
#   make LIBSECRET=1    passwords in the keyring (Secret Service) when one runs
#   make check          the tests that need no server (MIME, encodings, building)
PREFIX ?= /usr
LIBDIR ?= $(PREFIX)/lib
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
PKGS += gmodule-2.0
DEFS += -DHAVE_WEBKIT -DMAIL_WEB_MODULE='"$(LIBDIR)/g4-mail/g4-mail-web.so"'
WEB = g4-mail-web.so
endif
ifeq ($(LIBSECRET),1)
PKGS += libsecret-1
BASE += libsecret-1
DEFS += -DHAVE_LIBSECRET
endif

override CFLAGS += -std=gnu11 -Wall -Wextra $(DEFS) $(shell $(PKG_CONFIG) --cflags $(PKGS))
LDLIBS += $(shell $(PKG_CONFIG) --libs $(PKGS)) -lm

CORE = util.c mime.c build.c tls.c imap.c smtp.c store.c account.c sync.c
UI = main.c icons.c window.c viewer.c compose.c prefs.c notify.c contacts.c
OBJ = $(CORE:.c=.o) $(UI:.c=.o)

all: g4-mail $(WEB)

g4-mail: $(OBJ)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(OBJ) $(LDLIBS)

$(OBJ) test.o: mail.h Makefile
viewer.o: web.h

# The HTML view: WebKit's, a module (web.h).
g4-mail-web.so: web.c web.h Makefile
	$(CC) $(CFLAGS) -fPIC $(shell $(PKG_CONFIG) --cflags webkit2gtk-4.1 gmodule-2.0) $(LDFLAGS) -shared -o $@ web.c \
		$(shell $(PKG_CONFIG) --libs webkit2gtk-4.1 gmodule-2.0)

# The tests: test.c stands in for the window.
mail-test: $(CORE:.c=.o) test.o
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(CORE:.c=.o) test.o $(LDLIBS)

check: mail-test
	./mail-test mime

install: g4-mail $(WEB)
	install -Dm755 g4-mail $(DESTDIR)$(PREFIX)/bin/g4-mail
	$(if $(WEB),install -Dm755 $(WEB) $(DESTDIR)$(LIBDIR)/g4-mail/$(WEB))
	install -Dm644 g4-mail.desktop $(DESTDIR)$(PREFIX)/share/applications/g4-mail.desktop

clean:
	rm -f g4-mail g4-mail-web.so mail-test *.o

.PHONY: all check install clean
