/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Voice Memos' sound, through GStreamer.
 *
 * Recording is two pipelines. The first hears the microphone and hands Voice Memos the
 * sound as floating-point samples, one channel at 48 kHz (appsink); Voice Memos keeps
 * the waveform's points from them, and, unless paused, passes them to the second, which
 * encodes and writes them (appsrc, opusenc, oggmux, filesink), timed by the samples
 * themselves: a pause leaves no gap in the file. Trim decodes a recording into the same
 * kind of encoder, keeping only the part chosen. Playing is playbin's. */
#include "voicememos.h"

#include <glib/gstdio.h>
#include <gst/gst.h>
#include <math.h>
#include <string.h>

#if G_BYTE_ORDER == G_BIG_ENDIAN
#define F32 "F32BE"
#else
#define F32 "F32LE"
#endif
#define RAW_CAPS "audio/x-raw,format=" F32 ",rate=48000,channels=1,layout=interleaved"

static gboolean have_opus;

static gboolean have(const char *element)
{
	GstElementFactory *f = gst_element_factory_find(element);
	if (f)
		gst_object_unref(f);
	return f != NULL;
}

gboolean audio_init(GError **error)
{
	if (!gst_init_check(NULL, NULL, error))
		return FALSE;
	have_opus = have("opusenc");
	if (!have_opus && !have("vorbisenc")) {
		g_set_error(error, GST_CORE_ERROR, GST_CORE_ERROR_MISSING_PLUGIN,
			    "There's no Opus or Vorbis encoder (gst-plugins-opus, or gst-plugins-base with vorbis).");
		return FALSE;
	}
	return TRUE;
}

const char *audio_extension(void) { return have_opus ? "opus" : "ogg"; }

/* ---- The waveform's points: the loudest sample of each fiftieth of a second ---- */

typedef struct {
	GByteArray *peaks;
	float level;
	int count;
} Peaks;

static void peaks_add(Peaks *p, const float *s, gsize n)
{
	for (gsize i = 0; i < n; i++) {
		float v = s[i] < 0 ? -s[i] : s[i];
		if (v > p->level)
			p->level = v;
		if (++p->count == PEAK_SAMPLES) {
			guint8 b = (guint8)(MIN(p->level, 1.0f) * 255 + .5f);
			g_byte_array_append(p->peaks, &b, 1);
			p->level = 0;
			p->count = 0;
		}
	}
}

static void peaks_flush(Peaks *p)
{
	if (p->count) {
		guint8 b = (guint8)(MIN(p->level, 1.0f) * 255 + .5f);
		g_byte_array_append(p->peaks, &b, 1);
		p->level = 0;
		p->count = 0;
	}
}

/* ---- The encoder: samples in, an Ogg file out ---- */

typedef struct {
	GstElement *pipe, *src;
	gint64 pushed;
	guint watch;
	void (*ended)(gpointer, gboolean ok, const char *error);
	gpointer data;
} Encoder;

static Encoder *encoder_new(const char *path, GError **error)
{
	const char *enc = have_opus ? "opusenc bitrate=32000 audio-type=voice complexity=4"
				    : "vorbisenc quality=0.35";
	g_autofree char *desc = g_strdup_printf("appsrc name=src format=time block=true max-bytes=400000 caps=" RAW_CAPS
						" ! audioconvert ! %s ! oggmux ! filesink name=out", enc);
	GstElement *pipe = gst_parse_launch(desc, error);
	if (!pipe)
		return NULL;
	Encoder *e = g_new0(Encoder, 1);
	e->pipe = pipe;
	e->src = gst_bin_get_by_name(GST_BIN(pipe), "src");
	GstElement *out = gst_bin_get_by_name(GST_BIN(pipe), "out");
	g_object_set(out, "location", path, NULL);
	gst_object_unref(out);
	gst_element_set_state(pipe, GST_STATE_PLAYING);
	return e;
}

static void encoder_push(Encoder *e, const float *s, gsize n)
{
	if (!n)
		return;
	GstBuffer *b = gst_buffer_new_memdup(s, n * sizeof(float));
	GST_BUFFER_PTS(b) = gst_util_uint64_scale(e->pushed, GST_SECOND, RATE);
	GST_BUFFER_DURATION(b) = gst_util_uint64_scale(n, GST_SECOND, RATE);
	e->pushed += n;
	GstFlowReturn r;
	g_signal_emit_by_name(e->src, "push-buffer", b, &r);
	gst_buffer_unref(b);
}

static gboolean encoder_bus(GstBus *bus, GstMessage *m, gpointer u)
{
	(void)bus;
	Encoder *e = u;
	if (GST_MESSAGE_TYPE(m) != GST_MESSAGE_EOS && GST_MESSAGE_TYPE(m) != GST_MESSAGE_ERROR)
		return G_SOURCE_CONTINUE;
	g_autofree char *why = NULL;
	if (GST_MESSAGE_TYPE(m) == GST_MESSAGE_ERROR) {
		GError *err = NULL;
		gst_message_parse_error(m, &err, NULL);
		why = g_strdup(err ? err->message : "the file couldn't be written");
		g_clear_error(&err);
	}
	gst_element_set_state(e->pipe, GST_STATE_NULL);
	e->watch = 0;
	if (e->ended)
		e->ended(e->data, why == NULL, why);
	return G_SOURCE_REMOVE;
}

/* No more samples: the file is finished, and then ended is called. */
static void encoder_end(Encoder *e, void (*ended)(gpointer, gboolean, const char *), gpointer data)
{
	e->ended = ended;
	e->data = data;
	GstBus *bus = gst_element_get_bus(e->pipe);
	e->watch = gst_bus_add_watch(bus, encoder_bus, e);
	gst_object_unref(bus);
	GstFlowReturn r;
	g_signal_emit_by_name(e->src, "end-of-stream", &r);
}

static void encoder_free(Encoder *e)
{
	if (!e)
		return;
	if (e->watch)
		g_source_remove(e->watch);
	gst_element_set_state(e->pipe, GST_STATE_NULL);
	gst_object_unref(e->src);
	gst_object_unref(e->pipe);
	g_free(e);
}

/* ---- Recording ---- */

/* ---- Automatic level: a G4's built-in microphone records some 30 dB quieter than speech
 * should be (the PowerBooks' sound chips have no input gain in Linux), so the samples are
 * brought up towards a normal speaking level (about -20 dBFS), by at most 30 dB. The gain
 * rises slowly while someone speaks, falls quickly when it's loud, holds still in the
 * quiet between words (so the hiss isn't pumped up), and a soft limiter keeps a sudden
 * loud sound from clipping harshly. A USB microphone that is already loud is left about
 * as it is. ---- */

typedef struct {
	float gain, env;
	float *buf;
	gsize cap;
} Level;

#define LEVEL_TARGET 0.1f        /* -20 dBFS, speech's usual level */
#define LEVEL_MAX_GAIN 31.6f     /* +30 dB */
#define LEVEL_GATE 0.0006f       /* below this (about -64 dBFS) it's the quiet between words */

static float soft_limit(float y)
{
	float a = y < 0 ? -y : y;
	if (a <= 0.9f)
		return y;
	float l = 0.9f + 0.1f * tanhf((a - 0.9f) / 0.1f);
	return y < 0 ? -l : l;
}

/* Brings the n samples at f to level, into l->buf; returns it. */
static const float *level_apply(Level *l, const float *f, gsize n)
{
	if (!n)
		return f;
	if (l->cap < n) {
		l->buf = g_renew(float, l->buf, n);
		l->cap = n;
	}
	double sum = 0;
	for (gsize i = 0; i < n; i++)
		sum += (double)f[i] * f[i];
	float rms = (float)sqrt(sum / n);
	l->env += (rms - l->env) * (rms > l->env ? 0.3f : 0.02f);
	float want = l->gain;
	if (l->env > LEVEL_GATE)
		want = CLAMP(LEVEL_TARGET / l->env, 1.0f, LEVEL_MAX_GAIN);
	float from = l->gain, to = l->gain + (want - l->gain) * (want < l->gain ? 0.3f : 0.04f);
	for (gsize i = 0; i < n; i++)
		l->buf[i] = soft_limit(f[i] * (from + (to - from) * (float)i / (float)n));
	l->gain = to;
	return l->buf;
}

struct Recorder {
	GstElement *capture;
	Encoder *enc;
	GMutex lock;
	Level level;
	Peaks peaks;
	gint64 samples;
	gboolean paused, stopping;
	guint watch;
	char *path;
	RecorderDone done;
	gpointer data;
};

static GstFlowReturn on_capture(GstElement *sink, gpointer u)
{
	Recorder *r = u;
	GstSample *s = NULL;
	g_signal_emit_by_name(sink, "pull-sample", &s);
	if (!s)
		return GST_FLOW_EOS;
	GstBuffer *b = gst_sample_get_buffer(s);
	GstMapInfo map;
	if (b && gst_buffer_map(b, &map, GST_MAP_READ)) {
		gsize n = map.size / sizeof(float);
		g_mutex_lock(&r->lock);
		gboolean keep = !r->paused && !r->stopping;
		const float *f = keep ? level_apply(&r->level, (const float *)map.data, n) : NULL;
		if (keep) {
			peaks_add(&r->peaks, f, n);
			r->samples += n;
		}
		g_mutex_unlock(&r->lock);
		if (keep)
			encoder_push(r->enc, f, n);
		gst_buffer_unmap(b, &map);
	}
	gst_sample_unref(s);
	return GST_FLOW_OK;
}

static gboolean capture_bus(GstBus *bus, GstMessage *m, gpointer u)
{
	(void)bus;
	Recorder *r = u;
	if (GST_MESSAGE_TYPE(m) != GST_MESSAGE_ERROR)
		return G_SOURCE_CONTINUE;
	GError *err = NULL;
	g_autofree char *dbg = NULL;
	gst_message_parse_error(m, &err, &dbg);
	g_printerr("g4-voicememos: %s (%s)\n", err ? err->message : "?", dbg ? dbg : "");
	g_autofree char *why = g_strdup(err ? err->message : "The microphone couldn't be opened.");
	g_clear_error(&err);
	r->watch = 0;
	RecorderDone done = r->done;
	gpointer data = r->data;
	recorder_cancel(r);
	if (done)
		done(r, FALSE, why, data);
	return G_SOURCE_REMOVE;
}

Recorder *recorder_start(const char *path, RecorderDone done, gpointer data, GError **error)
{
	const char *source = g_getenv("G4_VOICEMEMOS_SOURCE");
	if (!source || !*source)
		source = have("alsasrc") ? "alsasrc" : "autoaudiosrc";
	g_autofree char *desc = g_strdup_printf("%s ! audioconvert ! audioresample ! " RAW_CAPS
						" ! appsink name=sink emit-signals=true sync=false max-buffers=64", source);
	GstElement *cap = gst_parse_launch(desc, error);
	if (!cap)
		return NULL;
	Recorder *r = g_new0(Recorder, 1);
	g_mutex_init(&r->lock);
	r->peaks.peaks = g_byte_array_new();
	r->level.gain = 8.0f;   /* +18 dB to start: the built-in microphone is quiet; it settles in a second */
	r->capture = cap;
	r->path = g_strdup(path);
	r->done = done;
	r->data = data;
	r->enc = encoder_new(path, error);
	if (!r->enc) {
		recorder_free(r);
		return NULL;
	}
	GstElement *sink = gst_bin_get_by_name(GST_BIN(cap), "sink");
	g_signal_connect(sink, "new-sample", G_CALLBACK(on_capture), r);
	gst_object_unref(sink);
	GstBus *bus = gst_element_get_bus(cap);
	r->watch = gst_bus_add_watch(bus, capture_bus, r);
	gst_object_unref(bus);
	if (gst_element_set_state(cap, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE) {
		g_set_error(error, GST_RESOURCE_ERROR, GST_RESOURCE_ERROR_OPEN_READ,
			    "The microphone couldn't be opened.");
		recorder_cancel(r);
		recorder_free(r);
		return NULL;
	}
	return r;
}

void recorder_pause(Recorder *r, gboolean paused)
{
	g_mutex_lock(&r->lock);
	r->paused = paused;
	g_mutex_unlock(&r->lock);
}

gboolean recorder_paused(Recorder *r) { return r->paused; }

gint64 recorder_samples(Recorder *r)
{
	g_mutex_lock(&r->lock);
	gint64 n = r->samples;
	g_mutex_unlock(&r->lock);
	return n;
}

GByteArray *recorder_peaks(Recorder *r)
{
	g_mutex_lock(&r->lock);
	GByteArray *copy = g_byte_array_sized_new(r->peaks.peaks->len);
	g_byte_array_append(copy, r->peaks.peaks->data, r->peaks.peaks->len);
	g_mutex_unlock(&r->lock);
	return copy;
}

static void on_written(gpointer u, gboolean ok, const char *error)
{
	Recorder *r = u;
	if (r->done)
		r->done(r, ok, error, r->data);
}

void recorder_finish(Recorder *r)
{
	if (r->watch)
		g_source_remove(r->watch);
	r->watch = 0;
	g_mutex_lock(&r->lock);
	r->stopping = TRUE;
	peaks_flush(&r->peaks);
	g_mutex_unlock(&r->lock);
	gst_element_set_state(r->capture, GST_STATE_NULL);
	encoder_end(r->enc, on_written, r);
}

void recorder_cancel(Recorder *r)
{
	if (r->watch)
		g_source_remove(r->watch);
	r->watch = 0;
	r->done = NULL;
	g_mutex_lock(&r->lock);
	r->stopping = TRUE;
	g_mutex_unlock(&r->lock);
	gst_element_set_state(r->capture, GST_STATE_NULL);
	if (r->enc)
		gst_element_set_state(r->enc->pipe, GST_STATE_NULL);
	g_unlink(r->path);
}

void recorder_free(Recorder *r)
{
	if (!r)
		return;
	if (r->watch)
		g_source_remove(r->watch);
	gst_element_set_state(r->capture, GST_STATE_NULL);
	gst_object_unref(r->capture);
	encoder_free(r->enc);
	g_byte_array_unref(r->peaks.peaks);
	g_mutex_clear(&r->lock);
	g_free(r->level.buf);
	g_free(r->path);
	g_free(r);
}

/* ---- Playing ---- */

struct Player {
	GstElement *bin;
	guint watch;
	gboolean playing;
	void (*ended)(gpointer);
	gpointer data;
};

static gboolean player_bus(GstBus *bus, GstMessage *m, gpointer u)
{
	(void)bus;
	Player *p = u;
	if (GST_MESSAGE_TYPE(m) == GST_MESSAGE_EOS || GST_MESSAGE_TYPE(m) == GST_MESSAGE_ERROR) {
		if (GST_MESSAGE_TYPE(m) == GST_MESSAGE_ERROR) {
			GError *err = NULL;
			gst_message_parse_error(m, &err, NULL);
			g_printerr("g4-voicememos: playing: %s\n", err ? err->message : "?");
			g_clear_error(&err);
		}
		p->playing = FALSE;
		gst_element_set_state(p->bin, GST_STATE_PAUSED);
		if (p->ended)
			p->ended(p->data);
	}
	return G_SOURCE_CONTINUE;
}

Player *player_new(void (*ended)(gpointer), gpointer data)
{
	Player *p = g_new0(Player, 1);
	p->bin = gst_element_factory_make("playbin", NULL);
	if (!p->bin) {
		g_free(p);
		return NULL;
	}
	g_object_set(p->bin, "flags", 0x02 /* audio only */, NULL);
	/* For tests on a machine with no sound: G4_VOICEMEMOS_SINK="fakesink sync=true". */
	const char *sink = g_getenv("G4_VOICEMEMOS_SINK");
	if (sink && *sink) {
		GstElement *s = gst_parse_bin_from_description(sink, TRUE, NULL);
		if (s)
			g_object_set(p->bin, "audio-sink", s, NULL);
	}
	p->ended = ended;
	p->data = data;
	GstBus *bus = gst_element_get_bus(p->bin);
	p->watch = gst_bus_add_watch(bus, player_bus, p);
	gst_object_unref(bus);
	return p;
}

void player_open(Player *p, const char *path)
{
	gst_element_set_state(p->bin, GST_STATE_NULL);
	p->playing = FALSE;
	g_autofree char *uri = g_filename_to_uri(path, NULL, NULL);
	g_object_set(p->bin, "uri", uri, NULL);
	/* Ready to play, and to be scrubbed, at once. */
	gst_element_set_state(p->bin, GST_STATE_PAUSED);
}

void player_close(Player *p)
{
	gst_element_set_state(p->bin, GST_STATE_NULL);
	p->playing = FALSE;
}

void player_play(Player *p)
{
	gst_element_set_state(p->bin, GST_STATE_PLAYING);
	p->playing = TRUE;
}

void player_pause(Player *p)
{
	gst_element_set_state(p->bin, GST_STATE_PAUSED);
	p->playing = FALSE;
}

gboolean player_playing(Player *p) { return p->playing; }

double player_position(Player *p)
{
	gint64 pos = 0;
	if (!gst_element_query_position(p->bin, GST_FORMAT_TIME, &pos))
		return -1;
	return (double)pos / GST_SECOND;
}

void player_seek(Player *p, double secs)
{
	gst_element_seek_simple(p->bin, GST_FORMAT_TIME, GST_SEEK_FLAG_FLUSH | GST_SEEK_FLAG_ACCURATE,
				(gint64)(MAX(secs, 0) * GST_SECOND));
}

/* ---- Reading a recording: its waveform, and Trim ---- */

typedef struct {
	GstElement *pipe;
	Encoder *enc;
	Peaks peaks;
	gint64 at, from, to;
	char *out, *tmp;
	DecodeDone done;
	gpointer data;
} Decode;

static GstFlowReturn on_decoded(GstElement *sink, gpointer u)
{
	Decode *d = u;
	GstSample *s = NULL;
	g_signal_emit_by_name(sink, "pull-sample", &s);
	if (!s)
		return GST_FLOW_EOS;
	GstBuffer *b = gst_sample_get_buffer(s);
	GstMapInfo map;
	if (b && gst_buffer_map(b, &map, GST_MAP_READ)) {
		const float *f = (const float *)map.data;
		gint64 n = (gint64)(map.size / sizeof(float));
		/* The part of this buffer within [from, to). */
		gint64 a = MAX(d->from - d->at, 0), z = d->to < 0 ? n : MIN(d->to - d->at, n);
		if (z > a) {
			peaks_add(&d->peaks, f + a, (gsize)(z - a));
			if (d->enc)
				encoder_push(d->enc, f + a, (gsize)(z - a));
		}
		d->at += n;
		gst_buffer_unmap(b, &map);
	}
	gst_sample_unref(s);
	return GST_FLOW_OK;
}

static void decode_free(Decode *d)
{
	gst_object_unref(d->pipe);
	encoder_free(d->enc);
	g_byte_array_unref(d->peaks.peaks);
	g_free(d->out);
	g_free(d->tmp);
	g_free(d);
}

static void decode_finished(Decode *d, gboolean ok)
{
	gint64 kept = (d->to < 0 ? d->at : MIN(d->to, d->at)) - MIN(d->from, d->at);
	if (d->done)
		d->done(ok, ok ? d->peaks.peaks : NULL, ok ? kept : 0, d->data);
	decode_free(d);
}

static void on_trim_written(gpointer u, gboolean ok, const char *error)
{
	Decode *d = u;
	if (ok && g_rename(d->tmp, d->out) != 0)
		ok = FALSE;
	if (!ok) {
		g_printerr("g4-voicememos: trimming: %s\n", error ? error : "couldn't replace the recording");
		g_unlink(d->tmp);
	}
	decode_finished(d, ok);
}

static gboolean decode_bus(GstBus *bus, GstMessage *m, gpointer u)
{
	(void)bus;
	Decode *d = u;
	if (GST_MESSAGE_TYPE(m) != GST_MESSAGE_EOS && GST_MESSAGE_TYPE(m) != GST_MESSAGE_ERROR)
		return G_SOURCE_CONTINUE;
	gboolean ok = GST_MESSAGE_TYPE(m) == GST_MESSAGE_EOS;
	if (!ok) {
		GError *err = NULL;
		gst_message_parse_error(m, &err, NULL);
		g_printerr("g4-voicememos: reading: %s\n", err ? err->message : "?");
		g_clear_error(&err);
	}
	gst_element_set_state(d->pipe, GST_STATE_NULL);
	peaks_flush(&d->peaks);
	if (ok && d->enc)
		encoder_end(d->enc, on_trim_written, d);
	else {
		if (d->tmp)
			g_unlink(d->tmp);
		decode_finished(d, ok);
	}
	return G_SOURCE_REMOVE;
}

void decode_file(const char *path, gint64 from, gint64 to, const char *out, DecodeDone done, gpointer data)
{
	GError *e = NULL;
	GstElement *pipe = gst_parse_launch("filesrc name=in ! decodebin ! audioconvert ! audioresample ! " RAW_CAPS
					    " ! appsink name=sink emit-signals=true sync=false max-buffers=16", &e);
	if (!pipe) {
		g_printerr("g4-voicememos: %s\n", e ? e->message : "?");
		g_clear_error(&e);
		done(FALSE, NULL, 0, data);
		return;
	}
	Decode *d = g_new0(Decode, 1);
	d->pipe = pipe;
	d->peaks.peaks = g_byte_array_new();
	d->from = MAX(from, 0);
	d->to = to;
	d->done = done;
	d->data = data;
	if (out) {
		/* Written beside it, then put in its place once whole. */
		d->out = g_strdup(out);
		g_autofree char *dir = g_path_get_dirname(out), *base = g_path_get_basename(out);
		g_autofree char *tmpname = g_strdup_printf(".%s.part", base);
		d->tmp = g_build_filename(dir, tmpname, NULL);
		d->enc = encoder_new(d->tmp, NULL);
	}
	GstElement *in = gst_bin_get_by_name(GST_BIN(pipe), "in");
	g_object_set(in, "location", path, NULL);
	gst_object_unref(in);
	GstElement *sink = gst_bin_get_by_name(GST_BIN(pipe), "sink");
	g_signal_connect(sink, "new-sample", G_CALLBACK(on_decoded), d);
	gst_object_unref(sink);
	GstBus *bus = gst_element_get_bus(pipe);
	gst_bus_add_watch(bus, decode_bus, d);
	gst_object_unref(bus);
	gst_element_set_state(pipe, GST_STATE_PLAYING);
}
