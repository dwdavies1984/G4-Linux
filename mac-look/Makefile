# The Mac Look's picture fitter (g4-fit-wallpaper).
PKG_CONFIG ?= pkg-config
CFLAGS ?= -O2
override CFLAGS += -std=gnu11 -Wall -Wextra $(shell $(PKG_CONFIG) --cflags gdk-pixbuf-2.0)
override LDLIBS += $(shell $(PKG_CONFIG) --libs gdk-pixbuf-2.0)

all: g4-fit-wallpaper
g4-fit-wallpaper: g4-fit-wallpaper.c
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $< $(LDLIBS)
clean:
	rm -f g4-fit-wallpaper
.PHONY: all clean
