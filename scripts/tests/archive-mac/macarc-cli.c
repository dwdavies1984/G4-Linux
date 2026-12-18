/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Test driver for apps/archive/macarc.c: macarc-cli [--recognise] FILE [DEST]
 * Expands FILE into DEST (made if missing), as Archive Utility would, and prints
 * OK, WARNING: ..., FAILED: ..., NOT MINE or (with --recognise) yes/no. */
#include "macarc.h"

#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

int main(int argc, char **argv)
{
	if (argc == 3 && !strcmp(argv[1], "--recognise")) {
		puts(macarc_recognise(argv[2]) ? "yes" : macarc_is_stuffit_x(argv[2]) ? "stuffit-x" : "no");
		return 0;
	}
	if (argc != 3) {
		fprintf(stderr, "usage: macarc-cli [--recognise] FILE [DEST]\n");
		return 2;
	}
	mkdir(argv[2], 0777);
	char *reason = NULL, *warning = NULL;
	MacArcResult r = macarc_expand(argv[1], argv[2], NULL, &reason, &warning);
	switch (r) {
	case MACARC_OK:
		if (warning)
			printf("WARNING: %s\n", warning);
		else
			puts("OK");
		break;
	case MACARC_NOT_MINE: puts("NOT MINE"); break;
	case MACARC_FAILED: printf("FAILED: %s\n", reason); break;
	case MACARC_STOPPED: puts("STOPPED"); break;
	}
	g_free(reason);
	g_free(warning);
	return r == MACARC_OK ? 0 : 1;
}
