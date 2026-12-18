/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Voice Memos: G4 Linux's voice recorder, in the spirit of the Mac's: record from the
 * microphone (the PowerBooks and iBooks have one built in) with the sound drawn as it
 * comes, then play recordings back, scrub through them, trim them, rename and delete
 * them. They're ordinary files in ~/Music/Voice Memos: Opus in Ogg (.opus), small
 * and clear for speech, or Ogg Vorbis (.ogg) where Opus isn't there.
 *
 * The sound comes in through ALSA (alsasrc) and GStreamer; G4_VOICEMEMOS_SOURCE can
 * name another source, for tests ("audiotestsrc is-live=true"). */
#pragma once

#include <gtk/gtk.h>

#define VM_APP_ID "org.g4linux.VoiceMemos"
#define VM_VERSION "1.0"

#define RATE 48000              /* everything is resampled to this, one channel */
#define PEAK_RATE 50            /* the waveform's points a second */
#define PEAK_SAMPLES (RATE / PEAK_RATE)

/* ---- Sound: audio.c ---- */

gboolean audio_init(GError **error);
const char *audio_extension(void);      /* "opus", or "ogg" */

typedef struct Recorder Recorder;
typedef void (*RecorderDone)(Recorder *r, gboolean ok, const char *error, gpointer data);
/* Record to path; problems (no microphone) come to done, with ok FALSE. */
Recorder *recorder_start(const char *path, RecorderDone done, gpointer data, GError **error);
void recorder_pause(Recorder *r, gboolean paused);
gboolean recorder_paused(Recorder *r);
gint64 recorder_samples(Recorder *r);
GByteArray *recorder_peaks(Recorder *r);        /* a copy, so far */
void recorder_finish(Recorder *r);              /* done is called once it's written */
void recorder_cancel(Recorder *r);              /* no file; done is not called */
void recorder_free(Recorder *r);

typedef struct Player Player;
Player *player_new(void (*ended)(gpointer), gpointer data);
void player_open(Player *p, const char *path);
void player_close(Player *p);
void player_play(Player *p);
void player_pause(Player *p);
gboolean player_playing(Player *p);
double player_position(Player *p);              /* seconds */
void player_seek(Player *p, double secs);

/* Read a recording for its waveform and length; with out, write the part from to to
 * (in samples; to < 0: the end) there too, as a new recording (Trim). */
typedef void (*DecodeDone)(gboolean ok, GByteArray *peaks, gint64 samples, gpointer data);
void decode_file(const char *path, gint64 from, gint64 to, const char *out, DecodeDone done, gpointer data);

/* ---- The recordings: memos.c ---- */

typedef struct {
	char *path, *name;      /* name: the file's, without .opus */
	gint64 recorded;        /* when, seconds since 1970 */
	gint64 samples;         /* how long; 0 until known */
	GByteArray *peaks;      /* the waveform, or NULL until read */
} Memo;

const char *memos_dir(void);
GPtrArray *memos_scan(void);                    /* Memo*, newest first */
void memo_free(Memo *m);
char *memos_new_name(void);                     /* "New Recording 3" */
char *memos_path_for(const char *name);
void memo_remember(Memo *m);                    /* its date and length, and waveform */
gboolean memo_rename(Memo *m, const char *name, GError **error);
gboolean memo_delete(Memo *m, GError **error);  /* to the Trash */
gboolean memo_load_peaks(Memo *m);              /* from the cache, if it's still right */

/* ---- The window: window.c ---- */

int vm_run(int argc, char **argv);
