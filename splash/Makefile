PREFIX ?= /usr
CC ?= cc
CFLAGS ?= -O2 -pipe
override CFLAGS += -std=gnu99 -Wall -Wextra
override LDLIBS += -lm

g4-splash: g4-splash.c
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $< $(LDLIBS)

test: test-render.c g4-splash.c
	$(CC) $(CFLAGS) -o test-render test-render.c $(LDLIBS) && ./test-render

install: g4-splash
	install -Dm755 g4-splash $(DESTDIR)$(PREFIX)/bin/g4-splash

clean:
	rm -f g4-splash test-render *.ppm

.PHONY: test install clean
