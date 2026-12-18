/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Sound: the output (which sound card), its volume and mute, and the alert volume,
 * through ALSA's mixer as the menu bar's volume does (volume.h).
 *
 * The output is ALSA's default card, which ~/.asoundrc names; System Settings writes
 * that file only when there's none or it's its own (apply.c), and keeps the choice in
 * ~/.config/g4linux/sound (output=CARD) so g4-settingsd can go back to the Mac's own
 * sound while a USB card is unplugged.
 *
 * The alert volume is the sound chip's Beep control where it has one (snd-powermac:
 * the PowerMac's beep plays through the speakers), else X's bell (alert-volume= in
 * the sound file, which g4-settingsd applies at login). */
#define _GNU_SOURCE
#include "settings.h"
#include "apply.h"
#include "volume.h"

#include <gdk/gdkx.h>
#include <glib-unix.h>
#include <string.h>

typedef struct {
	int index;
	char id[32], name[80];
	gboolean builtin;
	GtkWidget *radio;
} Card;

static GArray *cards;
static GtkWidget *out_group, *out_note, *vol_scale, *mute_check, *alert_scale, *alert_note;
static GtkWidget *first_radio;
static snd_mixer_t *mixer;
static snd_mixer_elem_t *vol_elem, *beep_elem;
static gboolean tas_drc, filling;
static GSList *watches;             /* the mixer's file descriptors, watched while the pane is shown */

/* ---- The cards ---- */

static void read_cards(void)
{
	if (cards)
		g_array_set_size(cards, 0);
	else
		cards = g_array_new(FALSE, TRUE, sizeof(Card));
	int i = -1;
	while (snd_card_next(&i) == 0 && i >= 0) {
		char hw[16];
		g_snprintf(hw, sizeof hw, "hw:%d", i);
		snd_ctl_t *ctl;
		if (snd_ctl_open(&ctl, hw, 0) < 0)
			continue;
		snd_ctl_card_info_t *info;
		snd_ctl_card_info_alloca(&info);
		/* Only cards that can play: a device with a playback stream. */
		gboolean plays = FALSE;
		if (snd_ctl_card_info(ctl, info) == 0) {
			int dev = -1;
			while (!plays && snd_ctl_pcm_next_device(ctl, &dev) == 0 && dev >= 0) {
				snd_pcm_info_t *pi;
				snd_pcm_info_alloca(&pi);
				snd_pcm_info_set_device(pi, (unsigned)dev);
				snd_pcm_info_set_stream(pi, SND_PCM_STREAM_PLAYBACK);
				plays = snd_ctl_pcm_info(ctl, pi) == 0;
			}
		}
		if (plays) {
			Card c = {.index = i};
			g_strlcpy(c.id, snd_ctl_card_info_get_id(info), sizeof c.id);
			const char *driver = snd_ctl_card_info_get_driver(info);
			/* The Mac's own: Apple's sound drivers (snd-aoa, snd-powermac), not USB's. */
			c.builtin = !g_str_has_prefix(driver, "USB") && (strstr(driver, "PMac") || strstr(driver, "Apple") ||
									 strstr(driver, "AOA") || strstr(snd_ctl_card_info_get_name(info), "PowerMac"));
			if (c.builtin)
				g_snprintf(c.name, sizeof c.name, "Built-in sound (%s)", snd_ctl_card_info_get_name(info));
			else
				g_strlcpy(c.name, snd_ctl_card_info_get_name(info), sizeof c.name);
			g_array_append_val(cards, c);
		}
		snd_ctl_close(ctl);
	}
}

/* ---- The mixer: the default card's (which follows ~/.asoundrc) ---- */

static void unwatch(void)
{
	for (GSList *w = watches; w; w = w->next)
		g_source_remove(GPOINTER_TO_UINT(w->data));
	g_slist_free(watches);
	watches = NULL;
}

static void fill_levels(void);

static gboolean on_mixer_event(int fd, GIOCondition c, gpointer u)
{
	(void)fd; (void)c; (void)u;
	if (mixer)
		snd_mixer_handle_events(mixer);
	fill_levels();
	return G_SOURCE_CONTINUE;
}

static void watch(void)
{
	unwatch();
	if (!mixer)
		return;
	int n = snd_mixer_poll_descriptors_count(mixer);
	struct pollfd fds[16];
	n = snd_mixer_poll_descriptors(mixer, fds, MIN(n, 16));
	for (int i = 0; i < n; i++)
		watches = g_slist_prepend(watches, GUINT_TO_POINTER(g_unix_fd_add(fds[i].fd, G_IO_IN, on_mixer_event, NULL)));
}

static void open_mixer(void)
{
	unwatch();
	if (mixer)
		snd_mixer_close(mixer);
	mixer = NULL;
	vol_elem = beep_elem = NULL;
	if (snd_mixer_open(&mixer, 0) < 0)
		return;
	if (snd_mixer_attach(mixer, "default") < 0 || snd_mixer_selem_register(mixer, NULL, NULL) < 0 || snd_mixer_load(mixer) < 0) {
		snd_mixer_close(mixer);
		mixer = NULL;
		return;
	}
	tas_drc = volume_has_tas3004_drc(mixer);
	vol_elem = volume_elem(mixer);
	for (snd_mixer_elem_t *e = snd_mixer_first_elem(mixer); e; e = snd_mixer_elem_next(e))
		if (!strcmp(snd_mixer_selem_get_name(e), "Beep") && snd_mixer_selem_has_playback_volume(e))
			beep_elem = e;
}

static void fill_levels(void)
{
	filling = TRUE;
	gtk_widget_set_sensitive(vol_scale, vol_elem != NULL);
	gtk_widget_set_sensitive(mute_check, vol_elem && snd_mixer_selem_has_playback_switch(vol_elem));
	if (vol_elem) {
		long lo, hi, v;
		snd_mixer_selem_get_playback_volume_range(vol_elem, &lo, &hi);
		long top = volume_top(vol_elem, lo, hi, tas_drc);
		if (top > lo && snd_mixer_selem_get_playback_volume(vol_elem, 0, &v) == 0)
			gtk_range_set_value(GTK_RANGE(vol_scale), CLAMP(100.0 * (v - lo) / (top - lo), 0, 100));
		int on = 1;
		if (snd_mixer_selem_has_playback_switch(vol_elem))
			snd_mixer_selem_get_playback_switch(vol_elem, 0, &on);
		gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(mute_check), !on);
	}
	if (beep_elem) {
		long lo, hi, v;
		snd_mixer_selem_get_playback_volume_range(beep_elem, &lo, &hi);
		if (hi > lo && snd_mixer_selem_get_playback_volume(beep_elem, 0, &v) == 0)
			gtk_range_set_value(GTK_RANGE(alert_scale), CLAMP(100.0 * (v - lo) / (hi - lo), 0, 100));
		gtk_label_set_text(GTK_LABEL(alert_note), "The alert sound plays through the speakers, at this volume.");
	} else {
		int v = alert_volume_load();
		gtk_range_set_value(GTK_RANGE(alert_scale), v < 0 ? 50 : v);
		gtk_label_set_text(GTK_LABEL(alert_note), "This sound card has no beep of its own: this is the alert bell's volume.");
	}
	filling = FALSE;
}

static void on_volume(GtkRange *r, gpointer u)
{
	(void)u;
	if (filling || !vol_elem)
		return;
	long lo, hi;
	snd_mixer_selem_get_playback_volume_range(vol_elem, &lo, &hi);
	long top = volume_top(vol_elem, lo, hi, tas_drc);
	double v = gtk_range_get_value(r) / 100;
	snd_mixer_selem_set_playback_volume_all(vol_elem, lo + (long)(CLAMP(v, 0, 1) * (top - lo) + .5));
	/* Turning it up unmutes, as the volume keys do. */
	if (v > 0 && snd_mixer_selem_has_playback_switch(vol_elem))
		snd_mixer_selem_set_playback_switch_all(vol_elem, 1);
	fill_levels();
}

static void on_mute(GtkToggleButton *b, gpointer u)
{
	(void)u;
	if (filling || !vol_elem || !snd_mixer_selem_has_playback_switch(vol_elem))
		return;
	snd_mixer_selem_set_playback_switch_all(vol_elem, !gtk_toggle_button_get_active(b));
}

static guint alert_timer;
static gboolean alert_save(gpointer u)
{
	(void)u;
	alert_timer = 0;
	int v = (int)gtk_range_get_value(GTK_RANGE(alert_scale));
	if (beep_elem) {
		long lo, hi;
		snd_mixer_selem_get_playback_volume_range(beep_elem, &lo, &hi);
		snd_mixer_selem_set_playback_volume_all(beep_elem, lo + (long)(v / 100.0 * (hi - lo) + .5));
	} else {
		g_autofree char *f = config_path("sound");
		g_autoptr(KvFile) kv = kv_load(f, "# Sound, from System Settings (g4-settingsd applies these at each login).\n");
		kv_set_int(kv, "alert-volume", v);
		kv_save(kv);
		apply_bell(GDK_DISPLAY_XDISPLAY(gdk_display_get_default()), v);
	}
	/* What it sounds like now. */
	gdk_display_beep(gdk_display_get_default());
	return G_SOURCE_REMOVE;
}

static void on_alert(GtkRange *r, gpointer u)
{
	(void)r; (void)u;
	if (filling)
		return;
	if (alert_timer)
		g_source_remove(alert_timer);
	alert_timer = g_timeout_add(300, alert_save, NULL);
}

/* ---- The output ---- */

static void fill_outputs(void);

static void on_output(GtkToggleButton *b, gpointer u)
{
	(void)u;
	if (filling || !gtk_toggle_button_get_active(b))
		return;
	Card *c = g_object_get_data(G_OBJECT(b), "card");
	/* The Mac's own (the first card): no .asoundrc of ours. Another: named in it. */
	gboolean own = c->builtin || c->index == 0;
	g_autofree char *f = config_path("sound");
	g_autoptr(KvFile) kv = kv_load(f, "# Sound, from System Settings (g4-settingsd applies these at each login).\n");
	kv_set(kv, "output", own ? "" : c->id);
	kv_save(kv);
	if (!sound_output_write(own ? NULL : c->id))
		message("The sound output couldn't be changed.", "~/.asoundrc couldn't be written.");
	open_mixer();
	watch();
	fill_levels();
}

static void fill_outputs(void)
{
	filling = TRUE;
	GList *kids = gtk_container_get_children(GTK_CONTAINER(out_group));
	for (GList *k = kids; k; k = k->next)
		gtk_widget_destroy(k->data);
	g_list_free(kids);
	g_object_set_data(G_OBJECT(out_group), "g4s-rows", NULL);
	first_radio = NULL;
	read_cards();
	gboolean ours = sound_asoundrc_ours();
	g_autofree char *now = sound_output_current();
	for (guint i = 0; i < cards->len; i++) {
		Card *c = &g_array_index(cards, Card, i);
		c->radio = first_radio ? gtk_radio_button_new_with_label_from_widget(GTK_RADIO_BUTTON(first_radio), c->name)
				       : gtk_radio_button_new_with_label(NULL, c->name);
		if (!first_radio)
			first_radio = c->radio;
		g_object_set_data(G_OBJECT(c->radio), "card", c);
		gboolean on = now ? !strcmp(now, c->id) : c->index == 0 || (i == 0);
		gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(c->radio), on);
		gtk_widget_set_sensitive(c->radio, ours);
		g_signal_connect(c->radio, "toggled", G_CALLBACK(on_output), NULL);
		group_add(out_group, c->radio);
	}
	if (!cards->len) {
		GtkWidget *none = gtk_label_new("This Mac has no sound card that Linux can play through.");
		gtk_label_set_xalign(GTK_LABEL(none), 0);
		group_add(out_group, none);
	}
	gtk_widget_show_all(out_group);
	gtk_label_set_text(GTK_LABEL(out_note), ours ? "Sound plugged in through USB shows here. While the one chosen is "
						      "unplugged, sound comes from the Mac's own."
						    : "Your own ~/.asoundrc chooses the sound output: System Settings leaves it alone.");
	filling = FALSE;
}

/* ---- The pane ---- */

void sound_shown(void)
{
	fill_outputs();
	open_mixer();
	watch();
	fill_levels();
}

void sound_hidden(void)
{
	unwatch();
}

GtkWidget *sound_build(void)
{
	GtkWidget *page = page_new();
	out_group = group_new(page, "Output");
	out_note = row_note(page, "");

	GtkWidget *g = group_new(page, "Volume");
	group_row(g, "Output volume", slider_new(0, 100, 1, NULL, NULL, &vol_scale));
	g_signal_connect(vol_scale, "value-changed", G_CALLBACK(on_volume), NULL);
	mute_check = gtk_check_button_new_with_label("Mute");
	g_signal_connect(mute_check, "toggled", G_CALLBACK(on_mute), NULL);
	group_row(g, NULL, mute_check);

	g = group_new(page, "Alerts");
	group_row(g, "Alert volume", slider_new(0, 100, 1, NULL, NULL, &alert_scale));
	g_signal_connect(alert_scale, "value-changed", G_CALLBACK(on_alert), NULL);
	alert_note = row_note(page, "");
	sound_shown();
	return page;
}
