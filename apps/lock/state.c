/* SPDX-License-Identifier: GPL-2.0-or-later */
/* state.c: the note that the screen is locked.
 *
 * While the screen is locked, $XDG_RUNTIME_DIR/g4-lock/locked$DISPLAY says so (in
 * ~/.cache/g4linux/g4-lock where there's no runtime folder). g4-session's loop looks
 * for it: if the locker stops while it's there, the loop starts it again at once,
 * and the new locker locks again before anything else.
 *
 * The note names a token kept on the X server's root window, so a note left from an
 * X server that has since ended (a crash, a restart) is known to be old. The root
 * window's _G4_LOCK_STATE says "locked" too, as a second sign that needs no file. */
#define _GNU_SOURCE
#include "lock.h"

#include <X11/Xatom.h>
#include <errno.h>
#include <fcntl.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static char dir[512], note[700];

static void make_dirs(const char *path)
{
	char p[512];
	snprintf(p, sizeof p, "%s", path);
	for (char *s = p + 1; *s; s++)
		if (*s == '/') {
			*s = 0;
			mkdir(p, 0700);
			*s = '/';
		}
	mkdir(p, 0700);
}

void state_init(void)
{
	const char *rt = getenv("XDG_RUNTIME_DIR");
	if (rt && *rt) {
		snprintf(dir, sizeof dir, "%s/g4-lock", rt);
	} else {
		const char *home = getenv("HOME");
		struct passwd *p = getpwuid(getuid());
		if (!home || !*home)
			home = p ? p->pw_dir : "/";
		snprintf(dir, sizeof dir, "%s/.cache/g4linux/g4-lock", home);
	}
	make_dirs(dir);
	struct stat st;
	if (lstat(dir, &st) < 0 || !S_ISDIR(st.st_mode) || st.st_uid != getuid()) {
		say("can't keep notes in %s: a locked screen that stops is locked again more slowly", dir);
		dir[0] = 0;
		return;
	}
	chmod(dir, 0700);
	/* One note for each display ("locked:0"), as the session's loop names it. */
	char display[128];
	snprintf(display, sizeof display, "%s", DisplayString(dpy));
	for (char *c = display; *c; c++)
		if (*c == '/')
			*c = '_';
	snprintf(note, sizeof note, "%s/locked%s", dir, display);
}

/* The X server's token: made once, kept on its root window until it ends. */
static bool root_token(char *out, bool make)
{
	Atom a = XInternAtom(dpy, "_G4_LOCK_TOKEN", False), type;
	int format;
	unsigned long n = 0, left;
	unsigned char *v = NULL;
	bool have = false;
	if (XGetWindowProperty(dpy, lock_root(), a, 0, 8, False, XA_STRING, &type, &format, &n, &left, &v) == Success &&
	    v && n == 16) {
		memcpy(out, v, 16);
		out[16] = 0;
		have = true;
	}
	if (v)
		XFree(v);
	if (have || !make)
		return have;
	unsigned char r[8] = {0};
	if (getrandom(r, sizeof r, 0) != sizeof r) {
		struct timespec t;
		clock_gettime(CLOCK_REALTIME, &t);
		memcpy(r, &t, sizeof r < sizeof t ? sizeof r : sizeof t);
		r[0] ^= getpid();
	}
	for (int i = 0; i < 8; i++)
		snprintf(out + 2 * i, 3, "%02x", r[i]);
	XChangeProperty(dpy, lock_root(), a, XA_STRING, 8, PropModeReplace, (unsigned char *)out, 16);
	XFlush(dpy);
	return true;
}

static bool root_says_locked(void)
{
	Atom a = XInternAtom(dpy, STATE_ATOM, False), type;
	int format;
	unsigned long n = 0, left;
	unsigned char *v = NULL;
	bool yes = false;
	if (XGetWindowProperty(dpy, lock_root(), a, 0, 8, False, XA_STRING, &type, &format, &n, &left, &v) == Success && v)
		yes = (n == 6 && !memcmp(v, "locked", 6)) || (n == 7 && !memcmp(v, "locking", 7));
	if (v)
		XFree(v);
	return yes;
}

bool state_locked_note(int *failures)
{
	*failures = 0;
	bool by_root = root_says_locked();
	if (!note[0])
		return by_root;
	int fd = open(note, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
	if (fd < 0)
		return by_root;
	char buf[128] = "";
	ssize_t n = read(fd, buf, sizeof buf - 1);
	close(fd);
	buf[n > 0 ? n : 0] = 0;
	char token[17] = "", current[17];
	int f = 0;
	sscanf(buf, "token %16s failures %d", token, &f);
	if (!root_token(current, false) || strcmp(token, current)) {
		/* From an X server that has gone: not this one's. */
		unlink(note);
		return by_root;
	}
	*failures = f > 0 && f < 1000 ? f : 0;
	return true;
}

void state_write(int failures)
{
	char token[17];
	root_token(token, true);
	if (!note[0])
		return;
	char tmp[720];
	snprintf(tmp, sizeof tmp, "%s.new", note);
	int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0600);
	if (fd < 0) {
		say("can't write %s: %s", tmp, strerror(errno));
		return;
	}
	dprintf(fd, "token %s\nfailures %d\n", token, failures);
	close(fd);
	if (rename(tmp, note) < 0)
		say("can't write %s: %s", note, strerror(errno));
}

void state_clear(void)
{
	if (note[0])
		unlink(note);
}
