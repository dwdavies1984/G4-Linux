PREFIX ?= /usr
CC ?= cc
CFLAGS ?= -O2 -pipe
override CFLAGS += -std=gnu99 -Wall -Wextra
override LDLIBS += -lm

velocity-splash: velocity-splash.c
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $< $(LDLIBS)

test: test-render.c velocity-splash.c
	$(CC) $(CFLAGS) -o test-render test-render.c $(LDLIBS) && ./test-render

install: velocity-splash
	install -Dm755 velocity-splash $(DESTDIR)$(PREFIX)/bin/velocity-splash

clean:
	rm -f velocity-splash test-render *.ppm

.PHONY: test install clean
