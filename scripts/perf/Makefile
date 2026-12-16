# perfwin: the performance pass's helper (scripts/perf/measure.sh).
CC ?= cc
CFLAGS ?= -O2 -pipe
override CFLAGS += -std=gnu11 -Wall -Wextra

perfwin: perfwin.c Makefile
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ perfwin.c -lX11 -lXdamage

clean:
	rm -f perfwin

.PHONY: clean
