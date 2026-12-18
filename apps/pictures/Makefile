# SPDX-License-Identifier: GPL-2.0-or-later
# g4-pictures: G4 Linux's picture viewer (GTK 3, GdkPixbuf and libexif), with Markup;
# and its PDF part, pdf.so (MuPDF), loaded only when a PDF is opened.
#   make && make DESTDIR=... install

PREFIX ?= /usr
LIBDIR ?= $(PREFIX)/lib
DESTDIR ?=
CC ?= cc
PKG_CONFIG ?= pkg-config
CFLAGS ?= -O2 -pipe
LDFLAGS ?=
MODULE_DIR = $(LIBDIR)/g4linux/pictures

PKGS = gtk+-3.0 libexif gmodule-2.0
override CFLAGS += -std=gnu11 -Wall -Wextra $(shell $(PKG_CONFIG) --cflags $(PKGS))
LDLIBS += $(shell $(PKG_CONFIG) --libs $(PKGS)) -lm

# MuPDF: from pkg-config, or given (MUPDF_CFLAGS, MUPDF_LIBS) where it has no .pc.
MUPDF_CFLAGS ?= $(shell $(PKG_CONFIG) --cflags mupdf)
MUPDF_LIBS ?= $(shell $(PKG_CONFIG) --libs mupdf)
PDF_CFLAGS = $(CFLAGS) -fPIC -fvisibility=hidden $(MUPDF_CFLAGS)
PDF_LIBS = $(shell $(PKG_CONFIG) --libs gtk+-3.0) $(MUPDF_LIBS) -lm

SRC = main.c loader.c view.c window.c markup.c imgmarkup.c
OBJ = $(SRC:.c=.o)
PDF_SRC = pdfwin.c pdfdoc.c markup.c
PDF_OBJ = $(PDF_SRC:%.c=pdf-%.o)

all: g4-pictures pdf.so

g4-pictures: $(OBJ)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(OBJ) $(LDLIBS)

$(OBJ): pictures.h markup.h imgmarkup.h pdf.h Makefile
window.o: override CFLAGS += -DPDF_MODULE_PATH='"$(MODULE_DIR)/pdf.so"'

pdf.so: $(PDF_OBJ)
	$(CC) $(PDF_CFLAGS) $(LDFLAGS) -shared -Wl,--as-needed -o $@ $(PDF_OBJ) $(PDF_LIBS)

pdf-%.o: %.c pdf.h pdfdoc.h markup.h Makefile
	$(CC) $(PDF_CFLAGS) -c -o $@ $<

install: all
	install -d $(DESTDIR)$(PREFIX)/bin $(DESTDIR)$(PREFIX)/share/applications $(DESTDIR)$(MODULE_DIR)
	install -m 755 g4-pictures $(DESTDIR)$(PREFIX)/bin/g4-pictures
	install -m 755 pdf.so $(DESTDIR)$(MODULE_DIR)/pdf.so
	install -m 644 g4-pictures.desktop $(DESTDIR)$(PREFIX)/share/applications/g4-pictures.desktop

clean:
	rm -f g4-pictures pdf.so $(OBJ) $(PDF_OBJ)

.PHONY: all install clean
