/* SPDX-License-Identifier: GPL-2.0-or-later */
/* g4-voicememos: G4 Linux's Voice Memos.
 *
 *   g4-voicememos      the Voice Memos window (the one already open, if there is one) */
#include "voicememos.h"

int main(int argc, char **argv)
{
	return vm_run(argc, argv);
}
