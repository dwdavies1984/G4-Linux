/* SPDX-License-Identifier: GPL-2.0-or-later */
/* A copy of shell/volume.h (g4linux/shell), so System Settings sets the volume to the
 * same top as the menu bar and the volume keys: keep the two the same. */
/*
 * The top of the volume, for the menu bar (g4-shell) and the welcome (g4-welcome).
 *
 * The G4s' TI sound chips (TAS3001, TAS3004) go on to +18 dB of digital boost:
 * their drivers give 176 (snd-powermac) or 177 (snd-aoa) half-dB steps, 0 dB 36
 * below the top. Boost alone only clips, so the volume stops at 0 dB; but the
 * TAS3004 has its compressor in front of the speakers (g4-sound sets it to
 * start at about -24 dB), and with it +12 dB was the loudest that sounded clean,
 * by ear, on a 12-inch PowerBook. The same chip under snd-aoa (15- and 17-inch
 * PowerBooks, iBooks) gets the same. The TAS3001's compressor counts otherwise:
 * 0 dB for it until one is tried. A driver that gives its levels in dB says
 * where 0 dB is itself.
 */
#include <alsa/asoundlib.h>
#include <string.h>

/* The TAS3004's compressor: its DRC Range runs 0-239. */
static int volume_has_tas3004_drc(snd_mixer_t *mixer)
{
	for (snd_mixer_elem_t *e = snd_mixer_first_elem(mixer); e; e = snd_mixer_elem_next(e))
		if (!strcmp(snd_mixer_selem_get_name(e), "DRC Range")) {
			long a = 0, b = 0;
			snd_mixer_selem_get_playback_volume_range(e, &a, &b);
			return b - a == 239;
		}
	return 0;
}

/* The volume control itself: Master, else the first with a playback volume
 * (not the compressor's range, which looks like one). */
static snd_mixer_elem_t *volume_elem(snd_mixer_t *mixer)
{
	snd_mixer_elem_t *found = NULL;
	for (snd_mixer_elem_t *e = snd_mixer_first_elem(mixer); e; e = snd_mixer_elem_next(e)) {
		const char *name = snd_mixer_selem_get_name(e);
		if (!snd_mixer_selem_has_playback_volume(e) || !strcmp(name, "DRC Range"))
			continue;
		if (!found || !strcmp(name, "Master"))
			found = e;
	}
	return found;
}

static long volume_top(snd_mixer_elem_t *e, long lo, long hi, int tas3004_drc)
{
	long min_db, max_db, v;
	if (snd_mixer_selem_get_playback_dB_range(e, &min_db, &max_db) == 0 && max_db > 0 &&
	    snd_mixer_selem_ask_playback_dB_vol(e, 0, -1, &v) == 0 && v > lo && v < hi)
		return v;
	if ((hi - lo == 176 || hi - lo == 177) && !strcmp(snd_mixer_selem_get_name(e), "Master"))
		return hi - (tas3004_drc ? 12 : 36);
	return hi;
}
