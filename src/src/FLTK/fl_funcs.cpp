// FLTK GUI related functions
//
// Copyright 2007-2018 by Daniel Noethen.
//
// This program is free software; you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation; either version 2, or (at your option)
// any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License for more details.
//
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <math.h>
#include <unistd.h>
#include <signal.h>
#include <time.h>
#include <sys/stat.h>
#include <pthread.h>

#ifndef WIN32
#include <sys/wait.h>
#else
#include <windows.h>
#include <FL/platform.H>
#endif

#include "gettext.h"
#include "config.h"

#include "cfg.h"
#include "butt.h"
#include "util.h"
#include "port_audio.h"
#include "port_midi.h"
#include "timer.h"
#include "flgui.h"
#include "fl_funcs.h"
#include "shoutcast.h"
#include "icecast.h"
#include "strfuncs.h"
#include "vorbis_encode.h"

pthread_mutex_t write_log_mutex = PTHREAD_MUTEX_INITIALIZER;

int get_bitrate_list_for_codec(int codec, int **bitrates)
{
    static int mp3[] = {8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320};
    static int aac[] = {8, 12, 16, 24, 32, 40, 48, 56, 64, 72, 80, 88, 96, 112, 128, 144, 160, 176, 192, 224, 256, 320, 384, 448, 512, 576, 640, 768, 896, 1024};
    static int ogg[] = {8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 136, 144, 160, 176, 192, 224, 256, 320, 384, 448, 500};
    static int opus[] = {8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160, 176, 192, 224, 256, 320, 384, 448, 510};

    int num_of_bitrates;

    switch (codec) {
    case CHOICE_MP3:
        *bitrates = mp3;
        num_of_bitrates = sizeof(mp3) / sizeof(int);
        break;
    case CHOICE_AAC:
        *bitrates = aac;
        num_of_bitrates = sizeof(aac) / sizeof(int);
        break;
    case CHOICE_OGG:
        *bitrates = ogg;
        num_of_bitrates = sizeof(ogg) / sizeof(int);
        break;
    case CHOICE_OPUS:
        *bitrates = opus;
        num_of_bitrates = sizeof(opus) / sizeof(int);
        break;
    default:
        num_of_bitrates = 0;
    }

    return num_of_bitrates;
}

int get_codec_index(char *codec)
{
    int codec_idx = 0;

    if (!strcmp(codec, "mp3")) {
        codec_idx = CHOICE_MP3;
    }
    else if (!strcmp(codec, "ogg")) {
        codec_idx = CHOICE_OGG;
    }
    else if (!strcmp(codec, "opus")) {
        codec_idx = CHOICE_OPUS;
    }
    else if (!strcmp(codec, "aac")) {
        codec_idx = CHOICE_AAC;
    }
    else if (!strcmp(codec, "flac")) {
        codec_idx = CHOICE_FLAC;
        fl_g->choice_rec_bitrate->hide();
    }
    else if (!strcmp(codec, "wav")) {
        codec_idx = CHOICE_WAV;
        fl_g->choice_rec_bitrate->hide();
    }

    return codec_idx;
}

int get_bitrate_index(int codec, int bitrate)
{
    int *bitrates;
    int num_of_bitrates = get_bitrate_list_for_codec(codec, &bitrates);

    for (int i = 0; i < num_of_bitrates; i++) {
        if (bitrates[i] == bitrate) {
            return i;
        }
    }

    return -1;
}

int stream_active_codec_idx(void)
{
    if (fl_g != NULL && fl_g->choice_cfg_codec != NULL && fl_g->choice_cfg_codec->value() >= 0) {
        return codec_ui_to_cfg(fl_g->choice_cfg_codec->value());
    }
    return codec_cfg_from_name(cfg.audio.codec);
}

int rec_active_codec_idx(void)
{
    if (fl_g != NULL && fl_g->choice_rec_codec != NULL && fl_g->choice_rec_codec->value() >= 0) {
        return codec_ui_to_cfg(fl_g->choice_rec_codec->value());
    }
    return codec_cfg_from_name(cfg.rec.codec);
}

Fl_Input_Choice *stream_codec_bitrate_widget(int codec)
{
    if (fl_g == NULL) return NULL;
    switch (codec) {
    case CHOICE_MP3:  return fl_g->choice_stream_mp3_bitrate;
    case CHOICE_OGG:  return fl_g->choice_stream_ogg_bitrate;
    case CHOICE_OPUS: return fl_g->choice_stream_opus_bitrate;
    case CHOICE_AAC:  return fl_g->choice_stream_aac_bitrate;
    default: return NULL;
    }
}

Fl_Input_Choice *rec_codec_bitrate_widget(int codec)
{
    if (fl_g == NULL) return NULL;
    switch (codec) {
    case CHOICE_MP3:  return fl_g->choice_rec_mp3_bitrate;
    case CHOICE_OGG:  return fl_g->choice_rec_ogg_bitrate;
    case CHOICE_OPUS: return fl_g->choice_rec_opus_bitrate;
    case CHOICE_AAC:  return fl_g->choice_rec_aac_bitrate;
    default: return NULL;
    }
}

/* CBR/ABR bitrate limits of libvorbis for the current direction/mode.
   Returns 0 in VBR mode or when CBR/ABR is unavailable at this rate. */
int vorbis_bitrate_range(int is_rec, int *lo, int *hi)
{
    int mode = is_rec ? cfg.vorbis_codec_rec.bitrate_mode : cfg.vorbis_codec_stream.bitrate_mode;
    if (mode == 1) {
        return 0;
    }
    int sr = is_rec ? snd_get_rec_samplerate() : snd_get_stream_samplerate();
    int ch = (cfg.audio.channel == 1) ? 1 : 2;
    return vorbis_enc_cbr_bitrate_limits(sr, ch, lo, hi);
}

int bitrate_allowed_for_codec(int codec, int is_rec, int bitrate)
{
    if (bitrate <= 0) return 0;
    if (codec == CHOICE_FLAC || codec == CHOICE_WAV) return 1;
    int *bitrates = NULL;
    int n = get_bitrate_list_for_codec(codec, &bitrates);
    if (n <= 0 || get_bitrate_index(codec, bitrate) < 0) return 0;
    if (codec == CHOICE_MP3) {
        int min_b = 0, max_b = 0;
        get_mp3_bitrate_bounds_for_sr(mp3_effective_samplerate(is_rec), &min_b, &max_b);
        return bitrate >= min_b && bitrate <= max_b;
    }
    if (codec == CHOICE_OGG) {
        int lo = 0, hi = 0;
        if (vorbis_bitrate_range(is_rec, &lo, &hi)) {
            return bitrate >= lo && bitrate <= hi;
        }
        return 1;
    }
    if (codec == CHOICE_OPUS) {
        return bitrate >= 8 && bitrate <= 510;
    }
    if (codec == CHOICE_AAC) {
        int profile = is_rec ? cfg.aac_codec_rec.profile : cfg.aac_codec_stream.profile;
        if (aac_profile_is_xhe(profile)) {
            return bitrate >= 12 && bitrate <= 384;
        }
        return 1;
    }
    return 1;
}

int bitrate_failsafe_for_codec(int codec, int is_rec, int requested)
{
    if (bitrate_allowed_for_codec(codec, is_rec, 128)) {
        return 128;
    }
    int *bitrates = NULL;
    int n = get_bitrate_list_for_codec(codec, &bitrates);
    int best = -1;
    int best_diff = 0;
    for (int i = 0; i < n; i++) {
        if (!bitrate_allowed_for_codec(codec, is_rec, bitrates[i])) continue;
        int d = abs(bitrates[i] - requested);
        if (best < 0 || d < best_diff) {
            best = bitrates[i];
            best_diff = d;
        }
    }
    return (best > 0) ? best : requested;
}

/* Value-only display sync: never clears or rebuilds a menu, so it is safe
   to call from inside a bitrate choice callback. */
void sync_stream_bitrate_display(int codec, int bitrate)
{
    if (fl_g == NULL || bitrate <= 0) return;
    if (stream_active_codec_idx() == codec && fl_g->choice_cfg_bitrate != NULL) {
        set_bitrate_choice_value(fl_g->choice_cfg_bitrate, codec, bitrate);
        fl_g->choice_cfg_bitrate->redraw();
    }
    Fl_Input_Choice *w = stream_codec_bitrate_widget(codec);
    if (w != NULL) {
        set_bitrate_choice_value(w, codec, bitrate);
        w->redraw();
    }
}

void sync_rec_bitrate_display(int codec, int bitrate)
{
    if (fl_g == NULL || bitrate <= 0) return;
    if (rec_active_codec_idx() == codec && fl_g->choice_rec_bitrate != NULL) {
        set_bitrate_choice_value(fl_g->choice_rec_bitrate, codec, bitrate);
        fl_g->choice_rec_bitrate->redraw();
    }
    Fl_Input_Choice *w = rec_codec_bitrate_widget(codec);
    if (w != NULL) {
        set_bitrate_choice_value(w, codec, bitrate);
        w->redraw();
    }
}

int aac_stream_classic_fmp4_effective(void)
{
#ifdef HAVE_LIBFDK_AAC
    if (aac_profile_is_xhe(cfg.aac_codec_stream.profile))
        return 1;  /* xHE-AAC (and Auto with xHE library) always streams fMP4 */
#endif
    return cfg.aac_codec_stream.classic_fmp4 ? 1 : 0;
}

void sync_aac_stream_from_cfg(void)
{
#ifdef HAVE_LIBFDK_AAC
    int classic_fmp4 = aac_stream_classic_fmp4_effective();
    aac_stream.channel = cfg.audio.channel;
    aac_stream.bitrate = cfg.audio.bitrate;
    aac_stream.samplerate = snd_get_stream_samplerate();
    aac_stream.bitrate_mode = cfg.aac_codec_stream.bitrate_mode;
    aac_stream.profile = cfg.aac_codec_stream.profile;
    aac_stream.afterburner = cfg.aac_codec_stream.afterburner == 0 ? 1 : 0;
    aac_stream.vbr_level = cfg.aac_codec_stream.vbr_level;
    aac_stream.mp4_mode = classic_fmp4;
    aac_stream.live_mp4 = classic_fmp4;
#endif
}

void sync_aac_rec_from_cfg(void)
{
#ifdef HAVE_LIBFDK_AAC
    aac_rec.channel = cfg.audio.channel;
    aac_rec.bitrate = cfg.rec.bitrate;
    aac_rec.samplerate = snd_get_rec_samplerate();
    aac_rec.bitrate_mode = cfg.aac_codec_rec.bitrate_mode;
    aac_rec.profile = cfg.aac_codec_rec.profile;
    aac_rec.afterburner = cfg.aac_codec_rec.afterburner == 0 ? 1 : 0;
    aac_rec.vbr_level = cfg.aac_codec_rec.vbr_level;
    /* fMP4 and MKV both need raw AUs + ASC; MKV suppresses the internal fMP4 mux. */
    aac_rec.raw_au_mode = (cfg.aac_codec_rec.container == 2) ? 1 : 0;
    aac_rec.mp4_mode = (cfg.aac_codec_rec.container == 1 || cfg.aac_codec_rec.container == 2) ? 1 : 0;
#endif
}

/* The AAC bitrate widgets carry the extended AAC bitrate list, an optional
   "<n>k (custom)" entry for a user supplied bitrate and a final "Custom..."
   entry which asks for a free bitrate value. */
int parse_bitrate_text(const char *txt)
{
    if (txt == NULL) {
        return -1;
    }
    while (*txt && (*txt < '0' || *txt > '9')) {
        txt++;
    }
    if (*txt == 0) {
        return -1;
    }
    int val = 0;
    while (*txt >= '0' && *txt <= '9') {
        val = val * 10 + (*txt - '0');
        if (val > 100000) {
            return -1;
        }
        txt++;
    }
    return val;
}

static int choice_index_for_bitrate_value(Fl_Input_Choice *ch, int bitrate)
{
    if (ch == NULL || ch->menubutton() == NULL) {
        return -1;
    }
    const Fl_Menu_Item *menu = ch->menubutton()->menu();
    if (menu == NULL) {
        return -1;
    }
    int count = ch->menubutton()->size();
    for (int i = 0; i < count; i++) {
        if (menu[i].label() != NULL && parse_bitrate_text(menu[i].label()) == bitrate) {
            return i;
        }
    }
    return -1;
}

void set_bitrate_choice_value(Fl_Input_Choice *ch, int codec, int bitrate)
{
    (void)codec;
    if (ch == NULL || bitrate <= 0) {
        return;
    }
    char br[32];
    snprintf(br, sizeof(br), "%ik", bitrate);
    int idx = choice_index_for_bitrate_value(ch, bitrate);
    if (idx >= 0 && ch->menubutton() != NULL && ch->menubutton()->size() > idx) {
        ch->value(idx);
    }
    else {
        ch->value(br);
    }
}

/* Vorbis quality entries: the config stores the actual encoder quality
   (0.0 .. 1.0, optionally down to -0.2 when the encoder DLL supports it).
   The GUI shows the oggenc Q scale (quality * 10, i.e. Q-1.000 .. Q10.000),
   matching the command line tool and the menu labels. */
struct VorbisQualityEntry {
    const char *label;
    float quality;
};

static const VorbisQualityEntry vorbis_quality_entries[] = {
    { "32k (Q-2)", -0.2f },
    { "48k (Q-1)", -0.1f },
    { "64k (Q0)", 0.0f },
    { "80k (Q1)", 0.1f },
    { "112k (Q3)", 0.3f },
    { "128k (Q4)", 0.4f },
    { "160k (Q5)", 0.5f },
    { "192k (Q6)", 0.6f },
    { "224k (Q7)", 0.7f },
    { "256k (Q8)", 0.8f },
    { "320k (Q9)", 0.9f },
    { "500k (Q10)", 1.0f },
};

void fill_vorbis_vbr_quality_choice(Fl_Input_Choice *ch)
{
    if (ch == NULL) {
        return;
    }
    ch->clear();
    ch->textsize(12);
    for (size_t i = 0; i < sizeof(vorbis_quality_entries) / sizeof(vorbis_quality_entries[0]); i++) {
        const VorbisQualityEntry &e = vorbis_quality_entries[i];
        /* Q-1/Q-2 are an extension of aoTuV-style encoder DLLs.  Only
           offer them when the loaded encoder accepts the negative value. */
        if (e.quality < 0.0f && !vorbis_enc_quality_supported(e.quality)) {
            continue;
        }
        ch->add(e.label);
    }
}

void set_vorbis_vbr_quality_value(Fl_Input_Choice *ch, float quality)
{
    if (ch == NULL) {
        return;
    }
    if (quality < -0.2f) {
        quality = -0.2f;
    }
    if (quality > 1.0f) {
        quality = 1.0f;
    }
    fill_vorbis_vbr_quality_choice(ch);
    char buf[16];
    /* Display on the oggenc Q scale (config keeps the raw encoder quality). */
    snprintf(buf, sizeof(buf), "%.3f", quality * 10.0f);
    ch->value(buf);
    ch->redraw();
}

/* Vorbis bitrate mode: the menu shows CBR, ABR, VBR while the config and the
   encoder use 0 = CBR, 1 = VBR, 2 = ABR. */
int vorbis_mode_to_cfg(int menu_index)
{
    if (menu_index == 1) {
        return 2; /* ABR */
    }
    if (menu_index == 2) {
        return 1; /* VBR */
    }
    return 0; /* CBR */
}

int vorbis_mode_to_menu(int cfg_mode)
{
    if (cfg_mode == 2) {
        return 1; /* ABR */
    }
    if (cfg_mode == 1) {
        return 2; /* VBR */
    }
    return 0; /* CBR */
}

/* UI codec order: MP3, AAC, VORBIS, OPUS, FLAC, WAV.
   Config enums keep their historical values:
   CHOICE_MP3=0, CHOICE_OGG=1, CHOICE_OPUS=2, CHOICE_AAC=3, CHOICE_FLAC=4, CHOICE_WAV=5. */
int codec_ui_to_cfg(int ui_index)
{
    static const int map[] = { CHOICE_MP3, CHOICE_AAC, CHOICE_OGG, CHOICE_OPUS, CHOICE_FLAC, CHOICE_WAV };
    if (ui_index < 0 || ui_index >= (int)(sizeof(map) / sizeof(map[0]))) {
        return CHOICE_MP3;
    }
    return map[ui_index];
}

int codec_cfg_to_ui(int cfg_index)
{
    static const int map[] = { 0, 2, 3, 1, 4, 5 }; /* MP3, OGG, OPUS, AAC, FLAC, WAV */
    if (cfg_index < 0 || cfg_index >= (int)(sizeof(map) / sizeof(map[0]))) {
        return 0;
    }
    return map[cfg_index];
}

/* MP3 bitrate mode UI order: CBR, ABR, VBR.
   Config/encoder values stay 0=CBR, 1=VBR, 2=ABR. */
int mp3_mode_ui_to_cfg(int menu_index)
{
    if (menu_index == 1) {
        return 2; /* ABR */
    }
    if (menu_index == 2) {
        return 1; /* VBR */
    }
    return 0; /* CBR */
}

int mp3_mode_cfg_to_ui(int cfg_mode)
{
    if (cfg_mode == 2) {
        return 1; /* ABR */
    }
    if (cfg_mode == 1) {
        return 2; /* VBR */
    }
    return 0; /* CBR */
}

/* MP3 VBR quality drop down: the entries document the approximate bitrate
   LAME produces for a given VBR quality.  The input field itself stays
   editable, so any quality between 0.000 and 9.999 can be typed. */
static const char *mp3_vbr_quality_menu_labels_stereo[11] = {
    "64k (Q9)", "80k (Q8)", "96k (Q7)", "112k (Q6)", "128k (Q5)",
    "144k (Q4, def.)", "160k (Q3)", "192k (Q2)", "224k (Q1)", "256k (Q0)",
    "320k (ABR)"
};
static const char *mp3_vbr_quality_menu_labels_mono[11] = {
    "32k (Q9)", "40k (Q8)", "48k (Q7)", "56k (Q6)", "64k (Q5)",
    "80k (Q4, def.)", "88k (Q3)", "96k (Q2)", "128k (Q1)", "144k (Q0)",
    "160k (ABR)"
};
/* Below 32 kHz LAME switches to the MPEG-2 bitrate range (8..160 kbps).
   The approximate VBR bitrates are lower there and the ABR entry is 160k. */
static const char *mp3_vbr_quality_menu_labels_stereo_low[11] = {
    "56k (Q9)", "64k (Q8)", "72k (Q7)", "80k (Q6)", "88k (Q5)",
    "100k (Q4, def.)", "108k (Q3)", "112k (Q2)", "128k (Q1)", "136k (Q0)",
    "160k (ABR)"
};
static const char *mp3_vbr_quality_menu_labels_mono_low[11] = {
    "32k (Q9)", "36k (Q8)", "40k (Q7)", "44k (Q6)", "52k (Q5)",
    "60k (Q4, def.)", "68k (Q3)", "72k (Q2)", "80k (Q1)", "88k (Q0)",
    "160k (ABR)"
};

static const char **mp3_vbr_quality_labels_for(int channel, int samplerate)
{
    int low_sr = (samplerate > 0 && samplerate <= 24000);
    if (channel == 1) {
        return low_sr ? mp3_vbr_quality_menu_labels_mono_low : mp3_vbr_quality_menu_labels_mono;
    }
    return low_sr ? mp3_vbr_quality_menu_labels_stereo_low : mp3_vbr_quality_menu_labels_stereo;
}

void fill_mp3_vbr_quality_choice(Fl_Input_Choice *ch, int channel, int samplerate)
{
    if (ch == NULL) {
        return;
    }
    const char **labels = mp3_vbr_quality_labels_for(channel, samplerate);
    ch->clear();
    ch->textsize(12);
    for (int i = 0; i < 11; i++) {
        ch->add(labels[i]);
    }
}

/* Menu index 0..9 -> quality 9..0, index 10 asks for ABR. */
int mp3_vbr_quality_menu_item(int channel, int idx, float *quality)
{
    (void)channel;
    if (idx < 0 || idx > 10) {
        return -1;
    }
    if (idx == 10) {
        return 1; /* ABR */
    }
    if (quality != NULL) {
        *quality = (float)(9 - idx);
    }
    return 0;
}

/* Return the menu index for an exact label match, or -1 for custom text. */
int mp3_vbr_quality_index_for_text(const char *txt, int channel, int samplerate)
{
    if (txt == NULL) {
        return -1;
    }
    while (*txt == ' ' || *txt == '\t') {
        txt++;
    }
    const char **labels = mp3_vbr_quality_labels_for(channel, samplerate);
    for (int i = 0; i < 11; i++) {
        if (strcmp(txt, labels[i]) == 0) {
            return i;
        }
    }
    return -1;
}

/* Approximate bitrate belonging to a quality menu row (ABR rows return the
   maximum of the current samplerate range). */
int mp3_vbr_quality_bitrate_for_index(int channel, int samplerate, int idx)
{
    if (idx < 0) {
        idx = 0;
    }
    if (idx > 10) {
        idx = 10;
    }
    const char *label = mp3_vbr_quality_labels_for(channel, samplerate)[idx];
    return atoi(label);
}

/* Round a custom quality to the nearest quality table row (Q9..Q0). */
int mp3_vbr_quality_nearest_index(float quality)
{
    int idx = (int)floorf(9.0f - quality + 0.5f);
    if (idx < 0) {
        idx = 0;
    }
    if (idx > 9) {
        idx = 9;
    }
    return idx;
}

void set_mp3_vbr_quality_choice_value(Fl_Input_Choice *ch, float quality, int channel, int samplerate)
{
    if (ch == NULL) {
        return;
    }
    if (quality < 0.0f) {
        quality = 0.0f;
    }
    if (quality > 9.999f) {
        quality = 9.999f;
    }
    fill_mp3_vbr_quality_choice(ch, channel, samplerate);

    char buf[16];
    snprintf(buf, sizeof(buf), "%.3f", quality);
    ch->value(buf);
    ch->redraw();
}

void sync_mp3_vbr_quality_widgets(void)
{
    if (fl_g == NULL) {
        return;
    }
    if (fl_g->choice_stream_mp3_vbr_quality != NULL) {
        set_mp3_vbr_quality_choice_value(fl_g->choice_stream_mp3_vbr_quality,
                                         cfg.mp3_codec_stream.vbr_quality, cfg.audio.channel,
                                         mp3_effective_samplerate(0));
    }
    if (fl_g->choice_rec_mp3_vbr_quality != NULL) {
        set_mp3_vbr_quality_choice_value(fl_g->choice_rec_mp3_vbr_quality,
                                         cfg.mp3_codec_rec.vbr_quality, cfg.audio.channel,
                                         mp3_effective_samplerate(1));
    }
}

/* Keep the MP3 channel selectors in sync with the global channel mode.
   "Auto" (0) is an independent LAME mode and is never rewritten by the
   global channel mode. The last explicit non-mono mode is remembered so
   switching back to stereo restores Stereo/Joint Stereo instead of always
   falling back to Joint Stereo. */
static void sync_one_mp3_channel(Fl_Choice *widget, int *cfg_mode, int *enc_mode,
                                 int channel, int *last_stereo_mode)
{
    if (*cfg_mode == 0) {
        *enc_mode = 0;
        if (widget != NULL) {
            widget->value(0);
        }
        return;
    }
    if (*cfg_mode >= 1 && *cfg_mode <= 2) {
        *last_stereo_mode = *cfg_mode;
    }
    if (channel == 1) {
        *cfg_mode = 3;
        *enc_mode = 3;
    }
    else if (*cfg_mode == 3) {
        *cfg_mode = *last_stereo_mode;
        *enc_mode = *last_stereo_mode;
    }
    if (widget != NULL) {
        widget->value(*cfg_mode);
    }
}

void sync_mp3_channel_widgets(int channel)
{
    static int last_stream_stereo_mode = 2;
    static int last_rec_stereo_mode = 2;

    if (fl_g == NULL) {
        return;
    }
    sync_one_mp3_channel(fl_g->choice_stream_mp3_stereo_mode,
                         &cfg.mp3_codec_stream.stereo_mode, &lame_stream.stereo_mode,
                         channel, &last_stream_stereo_mode);
    sync_one_mp3_channel(fl_g->choice_rec_mp3_stereo_mode,
                         &cfg.mp3_codec_rec.stereo_mode, &lame_rec.stereo_mode,
                         channel, &last_rec_stereo_mode);
}

/* --------------------------------------------------------------------------
   Per-direction output resampler (streaming / recording are independent).
   The device samplerate (cfg.audio.samplerate) is never changed by codecs;
   each direction has its own enable flag and rate.  Unsupported/entered
   invalid rates fail safe to 48000 Hz.  Opus always runs at 48000 Hz.
   -------------------------------------------------------------------------- */
static int g_resampler_rates[2][20];
static int g_resampler_rate_count[2] = {0, 0};
static const int g_resampler_candidates[] = {
    6000, 8000, 11025, 12000, 16000, 22050, 24000, 32000, 44100, 48000,
    64000, 88200, 96000
};
#define RESAMPLER_CANDIDATE_COUNT ((int)(sizeof(g_resampler_candidates) / sizeof(g_resampler_candidates[0])))

int codec_cfg_from_name(const char *codec)
{
    if (codec == NULL) {
        return -1;
    }
    if (!strcmp(codec, "mp3")) return CHOICE_MP3;
    if (!strcmp(codec, "ogg")) return CHOICE_OGG;
    if (!strcmp(codec, "opus")) return CHOICE_OPUS;
    if (!strcmp(codec, "aac")) return CHOICE_AAC;
    if (!strcmp(codec, "flac")) return CHOICE_FLAC;
    if (!strcmp(codec, "wav")) return CHOICE_WAV;
    return -1;
}

static int codec_rate_in_list(int rate, const int *list, int n)
{
    for (int i = 0; i < n; i++) {
        if (list[i] == rate) {
            return 1;
        }
    }
    return 0;
}

int codec_supports_samplerate(int codec, int is_rec, int rate)
{
    static const int aac_lc[] = {11025, 12000, 16000, 22050, 24000, 32000, 44100, 48000, 64000, 88200, 96000};
    static const int aac_he[] = {22050, 24000, 32000, 44100, 48000};
    static const int aac_xhe[] = {32000, 44100, 48000};
    static const int base_no6000[] = {8000, 11025, 12000, 16000, 22050, 24000, 32000, 44100, 48000};
    static const int base_6000[] = {6000, 8000, 11025, 12000, 16000, 22050, 24000, 32000, 44100, 48000, 64000, 88200, 96000};

    if (rate <= 0) {
        return 0;
    }
    switch (codec) {
    case CHOICE_MP3:
        return codec_rate_in_list(rate, base_no6000, (int)(sizeof(base_no6000) / sizeof(base_no6000[0])));
    case CHOICE_OGG:
    case CHOICE_FLAC:
    case CHOICE_WAV:
        return codec_rate_in_list(rate, base_6000, (int)(sizeof(base_6000) / sizeof(base_6000[0])));
    case CHOICE_OPUS:
        return rate == 48000;
    case CHOICE_AAC: {
        int profile = is_rec ? cfg.aac_codec_rec.profile : cfg.aac_codec_stream.profile;
        if (aac_profile_is_xhe(profile)) {
            return codec_rate_in_list(rate, aac_xhe, (int)(sizeof(aac_xhe) / sizeof(aac_xhe[0])));
        }
        if (profile == CHOICE_AAC_PROFILE_HE_AACv1 || profile == CHOICE_AAC_PROFILE_HE_AACv2) {
            return codec_rate_in_list(rate, aac_he, (int)(sizeof(aac_he) / sizeof(aac_he[0])));
        }
        return codec_rate_in_list(rate, aac_lc, (int)(sizeof(aac_lc) / sizeof(aac_lc[0])));
    }
    default:
        return 0;
    }
}

static int resampler_active_of(int is_rec)
{
    return is_rec ? cfg.audio.resampler_active_rec : cfg.audio.resampler_active;
}

static int resampler_freq_of(int is_rec)
{
    return is_rec ? cfg.audio.resampler_freq_rec : cfg.audio.resampler_freq;
}

static void resampler_set_of(int is_rec, int active, int freq)
{
    if (is_rec) {
        cfg.audio.resampler_active_rec = active ? 1 : 0;
        cfg.audio.resampler_freq_rec = active ? freq : 0;
    }
    else {
        cfg.audio.resampler_active = active ? 1 : 0;
        cfg.audio.resampler_freq = active ? freq : 0;
    }
}

static int resampler_direction_codec(int is_rec)
{
    if (fl_g != NULL) {
        Fl_Choice *ch = is_rec ? fl_g->choice_rec_codec : fl_g->choice_cfg_codec;
        if (ch != NULL) {
            return codec_ui_to_cfg(ch->value());
        }
    }
    return codec_cfg_from_name(is_rec ? cfg.rec.codec : cfg.audio.codec);
}

int resampler_rate_supported_dir(int is_rec, int rate)
{
    int codec = codec_cfg_from_name(is_rec ? cfg.rec.codec : cfg.audio.codec);
    if (codec < 0) {
        return rate > 0 && rate <= 384000;
    }
    return codec_supports_samplerate(codec, is_rec, rate);
}

static void compute_resampler_rates_dir(int is_rec)
{
    int codec = resampler_direction_codec(is_rec);
    int n = 0;
    for (int i = 0; i < RESAMPLER_CANDIDATE_COUNT; i++) {
        int rate = g_resampler_candidates[i];
        if (codec < 0 || codec_supports_samplerate(codec, is_rec, rate)) {
            g_resampler_rates[is_rec][n++] = rate;
        }
    }
    if (n == 0) {
        g_resampler_rates[is_rec][n++] = 48000;
    }
    g_resampler_rate_count[is_rec] = n;
}

int resampler_rate_count_dir(int is_rec)
{
    if (is_rec < 0 || is_rec > 1) {
        is_rec = 0;
    }
    compute_resampler_rates_dir(is_rec);
    return g_resampler_rate_count[is_rec];
}

int resampler_rate_at_dir(int idx, int is_rec)
{
    if (is_rec < 0 || is_rec > 1) {
        is_rec = 0;
    }
    int n = resampler_rate_count_dir(is_rec);
    if (idx <= 0 || idx > n) {
        return 0;
    }
    return g_resampler_rates[is_rec][idx - 1];
}

int resampler_index_for_rate_dir(int freq, int is_rec)
{
    if (is_rec < 0 || is_rec > 1) {
        is_rec = 0;
    }
    int n = resampler_rate_count_dir(is_rec);
    for (int i = 0; i < n; i++) {
        if (g_resampler_rates[is_rec][i] == freq) {
            return i + 1;
        }
    }
    return 0;
}

int resampler_rate_count(void) { return resampler_rate_count_dir(0); }
int resampler_rate_at(int idx) { return resampler_rate_at_dir(idx, 0); }
int resampler_index_for_rate(int freq) { return resampler_index_for_rate_dir(freq, 0); }

static int resampler_closest_supported(int is_rec, int codec, int reference_sr)
{
    int target = 0;
    int best_diff = 0x7fffffff;
    for (int i = 0; i < RESAMPLER_CANDIDATE_COUNT; i++) {
        int rate = g_resampler_candidates[i];
        if (codec >= 0 && !codec_supports_samplerate(codec, is_rec, rate)) {
            continue;
        }
        int diff = rate > reference_sr ? rate - reference_sr : reference_sr - rate;
        if (diff < best_diff) {
            best_diff = diff;
            target = rate;
        }
    }
    if (target <= 0) {
        target = 48000;
    }
    return target;
}

/* Ensure both directions use a rate supported by their active codec.
   Returns 1 when a resampler state was changed. */
int resampler_ensure_supported(int stream_codec, int rec_codec, int announce)
{
    int changed = 0;
    int device_sr = cfg.audio.samplerate;
    if (device_sr <= 0) {
        device_sr = 48000;
    }

    for (int is_rec = 0; is_rec < 2; is_rec++) {
        int codec = is_rec ? rec_codec : stream_codec;
        if (codec < 0) {
            codec = codec_cfg_from_name(is_rec ? cfg.rec.codec : cfg.audio.codec);
        }
        if (codec < 0) {
            continue;
        }
        int active = resampler_active_of(is_rec);
        int freq = resampler_freq_of(is_rec);
        int effective = (active && freq > 0 && freq <= 384000) ? freq : device_sr;
        int ok = codec_supports_samplerate(codec, is_rec, effective);
        if (ok && active && freq > 0 && freq <= 384000 && codec_supports_samplerate(codec, is_rec, freq)) {
            continue;
        }
        if (ok && !active) {
            continue;
        }
        int target;
        if (active && (!codec_supports_samplerate(codec, is_rec, effective))) {
            target = codec_supports_samplerate(codec, is_rec, 48000) ? 48000
                     : resampler_closest_supported(is_rec, codec, 48000);
        }
        else {
            target = resampler_closest_supported(is_rec, codec, effective);
        }
        int old_active = active;
        int old_freq = freq;
        resampler_set_of(is_rec, 1, target);
        changed = 1;
        if (announce && (!old_active || old_freq != target)) {
            char msg[256];
            snprintf(msg, sizeof(msg), _("Info: Resampler automatically set to %d Hz (codec does not support %d Hz)"),
                     target, effective);
            print_info(msg, 0);
        }
    }
    return changed;
}

int resampler_sanitize_dir(int is_rec, int announce)
{
    int codec = codec_cfg_from_name(is_rec ? cfg.rec.codec : cfg.audio.codec);
    int active = resampler_active_of(is_rec);
    int freq = resampler_freq_of(is_rec);
    int changed = 0;
    if (active) {
        if (freq <= 0 || freq > 384000 || (codec >= 0 && !codec_supports_samplerate(codec, is_rec, freq))) {
            resampler_set_of(is_rec, 1, 48000);
            changed = 1;
            if (announce) {
                print_info(_("Warning: Resampler rate is not supported by the codec; using 48000 Hz"), 1);
            }
        }
    }
    else if (freq < 0) {
        resampler_set_of(is_rec, 0, 0);
        changed = 1;
    }
    return changed;
}

/* Parse the resampler free-entry text: "Off" or a rate in Hz with an
   optional "Hz"/"hz" suffix. Returns 1 for Off, 2 for a rate, 0 if invalid. */
int resampler_parse_text(const char *txt, int *freq_out)
{
    if (freq_out != NULL) {
        *freq_out = 0;
    }
    if (txt == NULL) {
        return 0;
    }
    while (*txt == ' ' || *txt == '\t') {
        txt++;
    }
    char buf[64];
    size_t n = strlen(txt);
    while (n > 0 && (txt[n - 1] == ' ' || txt[n - 1] == '\t' || txt[n - 1] == '\r' || txt[n - 1] == '\n')) {
        n--;
    }
    if (n == 0 || n >= sizeof(buf)) {
        return 0;
    }
    memcpy(buf, txt, n);
    buf[n] = 0;
    if (!strcmp(buf, "Off") || !strcmp(buf, "off") || !strcmp(buf, "OFF") || !strcmp(buf, "0")) {
        return 1;
    }
    char *end = NULL;
    long v = strtol(buf, &end, 10);
    if (end == buf || v <= 0) {
        return 0;
    }
    while (*end == ' ' || *end == '\t') {
        end++;
    }
    if (*end != 0) {
        if ((end[0] == 'H' || end[0] == 'h') && (end[1] == 'z' || end[1] == 'Z') && end[2] == 0) {
            /* accept Hz suffix */
        }
        else {
            return 0;
        }
    }
    if (v > 384000) {
        return 0;
    }
    if (freq_out != NULL) {
        *freq_out = (int)v;
    }
    return 2;
}

void resampler_widget_set_dir(Fl_Input_Choice *ch, int active, int freq, int is_rec)
{
    if (ch == NULL) {
        return;
    }
    (void)active;
    if (freq <= 0) {
        freq = 48000;
    }
    int idx = resampler_index_for_rate_dir(freq, is_rec);
    if (idx > 0) {
        ch->value(idx - 1);
    }
    else {
        char buf[24];
        snprintf(buf, sizeof(buf), "%d Hz", freq);
        ch->value(buf);
    }
    ch->redraw();
}

void resampler_widget_set(Fl_Input_Choice *ch, int active, int freq)
{
    resampler_widget_set_dir(ch, active, freq, 0);
}

static void fill_resampler_choice_dir(Fl_Input_Choice *ch, int is_rec, int include_off)
{
    if (ch == NULL) {
        return;
    }
    int n = resampler_rate_count_dir(is_rec);
    ch->clear();
    if (include_off) {
        ch->add("Off");
    }
    char buf[24];
    for (int i = 0; i < n; i++) {
        snprintf(buf, sizeof(buf), "%d Hz", g_resampler_rates[is_rec][i]);
        ch->add(buf);
    }
}

void fill_resampler_choice(Fl_Input_Choice *ch, int is_rec, int include_off)
{
    fill_resampler_choice_dir(ch, is_rec, include_off);
}

void rebuild_resampler_choices(void)
{
    resampler_sanitize_dir(0, 0);
    resampler_sanitize_dir(1, 0);

    if (fl_g == NULL) {
        return;
    }
    if (fl_g->choice_cfg_resampler_stream != NULL) {
        fill_resampler_choice_dir(fl_g->choice_cfg_resampler_stream, 0, 0);
    }
    if (fl_g->choice_cfg_resampler_rec != NULL) {
        fill_resampler_choice_dir(fl_g->choice_cfg_resampler_rec, 1, 0);
    }
    for (int i = 0; i < 6; i++) {
        fill_resampler_choice_dir(fl_g->filter_stream[i].choice_resampler, 0, 0);
    }
    for (int i = 0; i < 6; i++) {
        fill_resampler_choice_dir(fl_g->filter_rec[i].choice_resampler, 1, 0);
    }
    if (fl_g->choice_cfg_resampler_stream != NULL) {
        resampler_widget_set_dir(fl_g->choice_cfg_resampler_stream, resampler_active_of(0), resampler_freq_of(0) > 0 ? resampler_freq_of(0) : 48000, 0);
    }
    if (fl_g->choice_cfg_resampler_rec != NULL) {
        resampler_widget_set_dir(fl_g->choice_cfg_resampler_rec, resampler_active_of(1), resampler_freq_of(1) > 0 ? resampler_freq_of(1) : 48000, 1);
    }
    sync_filter_widgets();
}

static void sync_one_filter(CodecFilterWidgets &f, int is_rec)
{
    if (f.check_lowpass != NULL) {
        f.check_lowpass->value(cfg.dsp.lowpass_active ? 1 : 0);
    }
    if (f.choice_lowpass != NULL) {
        char buf[32];
        double hz = (cfg.dsp.lowpass_freq > 0.0f) ? (double)cfg.dsp.lowpass_freq : 16000.0;
        snprintf(buf, sizeof(buf), "%g Hz", floor(hz + 0.5));
        f.choice_lowpass->value(buf);
        if (cfg.dsp.lowpass_active) {
            f.choice_lowpass->activate();
            if (f.choice_lowpass->input()) f.choice_lowpass->input()->activate();
        }
        else {
            f.choice_lowpass->deactivate();
            if (f.choice_lowpass->input()) f.choice_lowpass->input()->deactivate();
        }
    }
    if (f.check_resampler != NULL) {
        int active = resampler_active_of(is_rec);
        f.check_resampler->value(active ? 1 : 0);
        if (f.choice_resampler != NULL) {
            if (active) f.choice_resampler->activate();
            else f.choice_resampler->deactivate();
        }
    }
    if (f.choice_resampler != NULL) {
        int freq = resampler_freq_of(is_rec);
        resampler_widget_set_dir(f.choice_resampler, resampler_active_of(is_rec), freq > 0 ? freq : 48000, is_rec);
    }
    if (f.choice_channel != NULL) {
        f.choice_channel->value(cfg.audio.channel == 1 ? 0 : 1);
    }
}

static void sync_audio_filter_locks(void);

void sync_filter_widgets(void)
{
    if (fl_g == NULL) {
        return;
    }
    for (int i = 0; i < 6; i++) {
        sync_one_filter(fl_g->filter_stream[i], 0);
    }
    for (int i = 0; i < 6; i++) {
        sync_one_filter(fl_g->filter_rec[i], 1);
    }
    if (fl_g->check_cfg_resampler_stream != NULL) {
        fl_g->check_cfg_resampler_stream->value(resampler_active_of(0));
        if (fl_g->choice_cfg_resampler_stream != NULL) {
            if (resampler_active_of(0)) fl_g->choice_cfg_resampler_stream->activate();
            else fl_g->choice_cfg_resampler_stream->deactivate();
            resampler_widget_set_dir(fl_g->choice_cfg_resampler_stream, resampler_active_of(0), resampler_freq_of(0) > 0 ? resampler_freq_of(0) : 48000, 0);
        }
    }
    if (fl_g->check_cfg_resampler_rec != NULL) {
        fl_g->check_cfg_resampler_rec->value(resampler_active_of(1));
        if (fl_g->choice_cfg_resampler_rec != NULL) {
            if (resampler_active_of(1)) fl_g->choice_cfg_resampler_rec->activate();
            else fl_g->choice_cfg_resampler_rec->deactivate();
            resampler_widget_set_dir(fl_g->choice_cfg_resampler_rec, resampler_active_of(1), resampler_freq_of(1) > 0 ? resampler_freq_of(1) : 48000, 1);
        }
    }
    sync_audio_filter_locks();
}

int mp3_effective_samplerate(int is_rec)
{
    int sr = is_rec ? snd_get_rec_samplerate() : snd_get_stream_samplerate();
    int codec_sr = is_rec ? cfg.mp3_codec_rec.resampling_freq : cfg.mp3_codec_stream.resampling_freq;
    if (codec_sr > 0) {
        sr = codec_sr;
    }
    return sr;
}

void get_mp3_bitrate_bounds_for_sr(int sr, int *min_b, int *max_b)
{
    if (sr > 0 && sr <= 24000) {
        if (min_b) *min_b = 8;
        if (max_b) *max_b = 160;
    }
    else {
        if (min_b) *min_b = 32;
        if (max_b) *max_b = 320;
    }
}

int normalize_mp3_bitrate_for_sr(int sr, int bitrate)
{
    int *bitrates;
    int n = get_bitrate_list_for_codec(CHOICE_MP3, &bitrates);
    int min_b, max_b;
    get_mp3_bitrate_bounds_for_sr(sr, &min_b, &max_b);
    if (bitrate < min_b) {
        bitrate = min_b;
    }
    if (bitrate > max_b) {
        bitrate = max_b;
    }
    int best = 0;
    int best_diff = 1000000;
    int found = 0;
    for (int i = 0; i < n; i++) {
        if (bitrates[i] < min_b || bitrates[i] > max_b) {
            continue;
        }
        int d = abs(bitrates[i] - bitrate);
        if (!found || d < best_diff) {
            best = bitrates[i];
            best_diff = d;
            found = 1;
        }
    }
    return found ? best : min_b;
}

static void fill_mp3_vbr_choice(Fl_Input_Choice *ch, int sr, int bitrate)
{
    if (ch == NULL) {
        return;
    }
    int *bitrates;
    int n = get_bitrate_list_for_codec(CHOICE_MP3, &bitrates);
    int min_b, max_b;
    get_mp3_bitrate_bounds_for_sr(sr, &min_b, &max_b);
    bitrate = normalize_mp3_bitrate_for_sr(sr, bitrate);

    ch->clear();
    ch->textsize(12);
    int selected = -1;
    int idx = 0;
    for (int i = 0; i < n; i++) {
        if (bitrates[i] < min_b || bitrates[i] > max_b) {
            continue;
        }
        char br[16];
        snprintf(br, sizeof(br), "%ik", bitrates[i]);
        ch->add(br);
        if (bitrates[i] == bitrate) {
            selected = idx;
        }
        idx++;
    }
    if (selected >= 0) {
        ch->value(selected);
    }
    else {
        char br[16];
        snprintf(br, sizeof(br), "%ik", bitrate);
        ch->value(br);
    }
    ch->redraw();
}

void refresh_mp3_vbr_limits(void)
{
    int stream_sr = mp3_effective_samplerate(0);
    int rec_sr = mp3_effective_samplerate(1);

    if (fl_g->choice_stream_mp3_vbr_min_bitrate != NULL) {
        int val = normalize_mp3_bitrate_for_sr(stream_sr, cfg.mp3_codec_stream.vbr_min_bitrate);
        cfg.mp3_codec_stream.vbr_min_bitrate = val;
        lame_stream.vbr_min_bitrate = val;
        fill_mp3_vbr_choice(fl_g->choice_stream_mp3_vbr_min_bitrate, stream_sr, val);
    }
    if (fl_g->choice_stream_mp3_vbr_max_bitrate != NULL) {
        int val = normalize_mp3_bitrate_for_sr(stream_sr, cfg.mp3_codec_stream.vbr_max_bitrate);
        cfg.mp3_codec_stream.vbr_max_bitrate = val;
        lame_stream.vbr_max_bitrate = val;
        fill_mp3_vbr_choice(fl_g->choice_stream_mp3_vbr_max_bitrate, stream_sr, val);
    }
    if (fl_g->choice_rec_mp3_vbr_min_bitrate != NULL) {
        int val = normalize_mp3_bitrate_for_sr(rec_sr, cfg.mp3_codec_rec.vbr_min_bitrate);
        cfg.mp3_codec_rec.vbr_min_bitrate = val;
        lame_rec.vbr_min_bitrate = val;
        fill_mp3_vbr_choice(fl_g->choice_rec_mp3_vbr_min_bitrate, rec_sr, val);
    }
    if (fl_g->choice_rec_mp3_vbr_max_bitrate != NULL) {
        int val = normalize_mp3_bitrate_for_sr(rec_sr, cfg.mp3_codec_rec.vbr_max_bitrate);
        cfg.mp3_codec_rec.vbr_max_bitrate = val;
        lame_rec.vbr_max_bitrate = val;
        fill_mp3_vbr_choice(fl_g->choice_rec_mp3_vbr_max_bitrate, rec_sr, val);
    }
}

/* xHE-AAC CBR supports 12 kbps (mono only) and 16..384 kbps; the other
   entries of the AAC list cannot be encoded by the xHE encoder.  Legacy
   profiles offer the complete list without any annotations. */
static int aac_bitrate_visible_for_profile(int profile, int bitrate)
{
    if (!aac_profile_is_xhe(profile)) {
        return 1;
    }
    return bitrate >= 12 && bitrate <= 384;
}

static const char *aac_bitrate_label_suffix(int profile, int bitrate)
{
    if (aac_profile_is_xhe(profile) && bitrate == 12) {
        return " (mono only)";
    }
    return "";
}

static void fill_bitrate_choice_widget(Fl_Input_Choice *ch, int codec, int profile, int current_bitrate, int allow_custom, int samplerate, int textsize = 12, int vorbis_min = 0, int vorbis_max = 0)
{
    (void)current_bitrate;
    (void)allow_custom;
    int *bitrates;
    int num_of_bitrates = get_bitrate_list_for_codec(codec, &bitrates);
    char br[48];
    int mp3_min = 0;
    int mp3_max = 0;

    if (codec == CHOICE_MP3) {
        get_mp3_bitrate_bounds_for_sr(samplerate, &mp3_min, &mp3_max);
    }

    ch->clear();
    ch->textsize(textsize);

    for (int i = 0; i < num_of_bitrates; i++) {
        if (codec == CHOICE_MP3 && (bitrates[i] < mp3_min || bitrates[i] > mp3_max)) {
            continue;
        }
        if (codec == CHOICE_AAC && !aac_bitrate_visible_for_profile(profile, bitrates[i])) {
            continue;
        }
        if (codec == CHOICE_OGG && vorbis_max > 0 && (bitrates[i] < vorbis_min || bitrates[i] > vorbis_max)) {
            continue;
        }
        const char *mark = (codec == CHOICE_AAC) ? aac_bitrate_label_suffix(profile, bitrates[i]) : "";
        snprintf(br, sizeof(br), "%dk%s", bitrates[i], mark);
        ch->add(br);
    }
}

static int bitrate_choice_index_for_value(int codec, int current_bitrate)
{
    int *bitrates;
    int num_of_bitrates = get_bitrate_list_for_codec(codec, &bitrates);
    int idx = get_bitrate_index(codec, current_bitrate);
    if (idx >= 0) {
        return idx;
    }
    return num_of_bitrates; // the "<n>k (custom)" entry
}

static void rebuild_aac_tab_choices_preserve(Fl_Input_Choice *tab, int profile)
{
    if (tab == NULL) {
        return;
    }
    int prev = parse_bitrate_text(tab->value());
    char prev_text[64];
    snprintf(prev_text, sizeof(prev_text), "%s", tab->value() != NULL ? tab->value() : "");
    fill_bitrate_choice_widget(tab, CHOICE_AAC, profile, prev, 1, 0, 12);
    if (prev > 0) {
        set_bitrate_choice_value(tab, CHOICE_AAC, prev);
    }
    else if (prev_text[0] != 0) {
        tab->value(prev_text);
    }
    tab->redraw();
}

void rebuild_stream_aac_bitrate_choices(void)
{
    if (fl_g == NULL) {
        return;
    }
    int profile = cfg.aac_codec_stream.profile;
    rebuild_aac_tab_choices_preserve(fl_g->choice_stream_aac_bitrate, profile);
    if (fl_g->choice_cfg_bitrate != NULL &&
        (stream_active_codec_idx() == CHOICE_AAC || codec_cfg_from_name(cfg.audio.codec) == CHOICE_AAC)) {
        fill_bitrate_choice_widget(fl_g->choice_cfg_bitrate, CHOICE_AAC, profile, cfg.audio.bitrate, 1, 0, 14);
        set_bitrate_choice_value(fl_g->choice_cfg_bitrate, CHOICE_AAC, cfg.audio.bitrate);
    }
}

void rebuild_rec_aac_bitrate_choices(void)
{
    if (fl_g == NULL) {
        return;
    }
    int profile = cfg.aac_codec_rec.profile;
    rebuild_aac_tab_choices_preserve(fl_g->choice_rec_aac_bitrate, profile);
    if (fl_g->choice_rec_bitrate != NULL &&
        (rec_active_codec_idx() == CHOICE_AAC || codec_cfg_from_name(cfg.rec.codec) == CHOICE_AAC)) {
        fill_bitrate_choice_widget(fl_g->choice_rec_bitrate, CHOICE_AAC, profile, cfg.rec.bitrate, 1, 0, 14);
        set_bitrate_choice_value(fl_g->choice_rec_bitrate, CHOICE_AAC, cfg.rec.bitrate);
    }
}

/* VBR 0 and VBR 6 only exist in the xHE-AAC encoder; legacy profiles support
   VBR 1..5 and the encoder clamps out-of-range values. */
int aac_profile_is_xhe(int profile)
{
#ifdef HAVE_LIBFDK_AAC
    return profile == CHOICE_AAC_PROFILE_XHE ||
           (profile == CHOICE_AAC_PROFILE_AUTO && g_xhe_lib_available != 0);
#else
    (void)profile;
    return 0;
#endif
}

static void set_aac_vbr_menu_xhe_only(Fl_Choice *ch, int xhe)
{
    if (ch == NULL) {
        return;
    }
    const Fl_Menu_Item *menu = ch->menu();
    if (menu == NULL) {
        return;
    }
    for (int i = 0; i < 7 && menu[i].label() != NULL; i++) {
        if (i == 0 || i == 6) {
            Fl_Menu_Item *mi = const_cast<Fl_Menu_Item *>(&menu[i]);
            if (xhe) {
                mi->flags &= ~FL_MENU_INACTIVE;
            }
            else {
                mi->flags |= FL_MENU_INACTIVE;
            }
        }
    }
    ch->redraw();
}

/* Keep the selected tab in the stream/recording codec settings windows in
   sync with the global codec selectors on the main page. */
void sync_codec_tabs_from_main(void)
{
    if (fl_g == NULL) {
        return;
    }
    if (fl_g->tabs_stream_codec_settings != NULL && fl_g->choice_cfg_codec != NULL) {
        Fl_Group *tab = NULL;
        switch (codec_ui_to_cfg(fl_g->choice_cfg_codec->value())) {
        case CHOICE_MP3:
            tab = fl_g->tab_stream_mp3;
            break;
        case CHOICE_OGG:
            tab = fl_g->tab_stream_ogg;
            break;
        case CHOICE_OPUS:
            tab = fl_g->tab_stream_opus;
            break;
        case CHOICE_AAC:
            tab = fl_g->tab_stream_aac;
            break;
        case CHOICE_FLAC:
            tab = fl_g->tab_stream_flac;
            break;
        case CHOICE_WAV:
            tab = fl_g->tab_stream_wav;
            break;
        default:
            break;
        }
        if (tab != NULL && fl_g->tabs_stream_codec_settings->value() != tab) {
            fl_g->tabs_stream_codec_settings->value(tab);
        }
    }
    if (fl_g->tabs_rec_codec_settings != NULL && fl_g->choice_rec_codec != NULL) {
        Fl_Group *tab = NULL;
        switch (codec_ui_to_cfg(fl_g->choice_rec_codec->value())) {
        case CHOICE_MP3:
            tab = fl_g->tab_rec_mp3;
            break;
        case CHOICE_OGG:
            tab = fl_g->tab_rec_ogg;
            break;
        case CHOICE_OPUS:
            tab = fl_g->tab_rec_opus;
            break;
        case CHOICE_AAC:
            tab = fl_g->tab_rec_aac;
            break;
        case CHOICE_FLAC:
            tab = fl_g->tab_rec_flac;
            break;
        case CHOICE_WAV:
            tab = fl_g->tab_rec_wav;
            break;
        default:
            break;
        }
        if (tab != NULL && fl_g->tabs_rec_codec_settings->value() != tab) {
            fl_g->tabs_rec_codec_settings->value(tab);
        }
    }
}

void update_aac_gui_state(void)
{
    int stream_aac = (codec_ui_to_cfg(fl_g->choice_cfg_codec->value()) == CHOICE_AAC);
    int stream_vbr = (cfg.aac_codec_stream.bitrate_mode == CHOICE_VBR);
    int stream_xhe = aac_profile_is_xhe(cfg.aac_codec_stream.profile);
    int sl = stream_ui_locked() ? 1 : 0;
    int rl = recording ? 1 : 0;
    (void)stream_aac;

    set_aac_vbr_menu_xhe_only(fl_g->choice_stream_aac_vbr_level, stream_xhe);

    /* Widgets auf der AAC-Seite haengen nur vom AAC-Bitratemodus ab und nicht
       vom im Hauptfenster gewaehlten Codec; sonst bleiben sie nach einem
       Besuch der Opus-Seite deaktiviert.
       CBR-Bitrate und VBR-Level werden nie ausgegraut: beide bleiben
       editierbar, egal welcher Bitratemodus aktiv ist. */
    if (stream_vbr) {
        if (!stream_xhe) {
            if (cfg.aac_codec_stream.vbr_level < 1) {
                cfg.aac_codec_stream.vbr_level = 1;
            }
            else if (cfg.aac_codec_stream.vbr_level > 5) {
                cfg.aac_codec_stream.vbr_level = 5;
            }
#ifdef HAVE_LIBFDK_AAC
            aac_stream.vbr_level = cfg.aac_codec_stream.vbr_level;
#endif
        }
        if (sl) {
            fl_g->choice_stream_aac_bitrate->deactivate();
            fl_g->choice_stream_aac_vbr_level->deactivate();
        }
        else {
            fl_g->choice_stream_aac_bitrate->activate();
            fl_g->choice_stream_aac_vbr_level->activate();
        }
        fl_g->choice_stream_aac_vbr_level->value(cfg.aac_codec_stream.vbr_level);
    }
    else {
        if (sl) {
            fl_g->choice_stream_aac_bitrate->deactivate();
            fl_g->choice_stream_aac_vbr_level->deactivate();
        }
        else {
            fl_g->choice_stream_aac_bitrate->activate();
            fl_g->choice_stream_aac_vbr_level->activate();
        }
    }

    int rec_aac = (codec_ui_to_cfg(fl_g->choice_rec_codec->value()) == CHOICE_AAC);
    int rec_vbr = (cfg.aac_codec_rec.bitrate_mode == CHOICE_VBR);
    int rec_xhe = aac_profile_is_xhe(cfg.aac_codec_rec.profile);
    set_aac_vbr_menu_xhe_only(fl_g->choice_rec_aac_vbr_level, rec_xhe);

    if (rec_vbr) {
        if (!rec_xhe) {
            if (cfg.aac_codec_rec.vbr_level < 1) {
                cfg.aac_codec_rec.vbr_level = 1;
            }
            else if (cfg.aac_codec_rec.vbr_level > 5) {
                cfg.aac_codec_rec.vbr_level = 5;
            }
#ifdef HAVE_LIBFDK_AAC
            aac_rec.vbr_level = cfg.aac_codec_rec.vbr_level;
#endif
        }
        if (rl) {
            fl_g->choice_rec_aac_bitrate->deactivate();
            fl_g->choice_rec_aac_vbr_level->deactivate();
        }
        else {
            fl_g->choice_rec_aac_bitrate->activate();
            fl_g->choice_rec_aac_vbr_level->activate();
        }
        fl_g->choice_rec_aac_vbr_level->value(cfg.aac_codec_rec.vbr_level);
    }
    else {
        if (rl) {
            fl_g->choice_rec_aac_bitrate->deactivate();
            fl_g->choice_rec_aac_vbr_level->deactivate();
        }
        else {
            fl_g->choice_rec_aac_bitrate->activate();
            fl_g->choice_rec_aac_vbr_level->activate();
        }
    }
    (void)rec_aac;

    /* The fragmented MP4/M4A container is available for every AAC profile;
       the option stays enabled for xHE-AAC as well (uncheck for raw output). */
    if (fl_g->check_rec_aac_mp4 != NULL) {
        if (rl) fl_g->check_rec_aac_mp4->deactivate();
        else fl_g->check_rec_aac_mp4->activate();
        fl_g->check_rec_aac_mp4->value(cfg.rec.mp4_container ? 1 : 0);
    }
    /* Classic AAC stream container: legacy profiles can choose raw
       ADTS/LOAS or fMP4; xHE-AAC (and Auto with xHE library) is always fMP4. */
    if (fl_g->check_stream_aac_mp4 != NULL) {
        int classic_fmp4 = aac_stream_classic_fmp4_effective();
        int xhe = aac_profile_is_xhe(cfg.aac_codec_stream.profile);
        fl_g->check_stream_aac_mp4->value(classic_fmp4);
        fl_g->check_stream_aac_mp4->copy_label(gettext("Use fMP4"));
        if (sl || xhe) fl_g->check_stream_aac_mp4->deactivate();
        else fl_g->check_stream_aac_mp4->activate();
        fl_g->check_stream_aac_mp4->redraw();
    }
    if (fl_g->choice_stream_aac_profile != NULL) {
        if (sl) fl_g->choice_stream_aac_profile->deactivate();
        else fl_g->choice_stream_aac_profile->activate();
    }
    if (fl_g->choice_rec_aac_profile != NULL) {
        if (rl) fl_g->choice_rec_aac_profile->deactivate();
        else fl_g->choice_rec_aac_profile->activate();
    }

    /* Keep both AAC bitrate lists in sync with the selected profile:
       xHE-AAC shows only 12..384 kbps, legacy profiles show the full list. */
    rebuild_stream_aac_bitrate_choices();
    rebuild_rec_aac_bitrate_choices();
    sync_codec_tabs_from_main();
}

void update_stream_bitrate_list(int codec)
{
    if (fl_g == NULL || fl_g->choice_cfg_bitrate == NULL) {
        return;
    }
    int *bitrates = NULL;
    int num_of_bitrates = get_bitrate_list_for_codec(codec, &bitrates);
    fl_g->choice_cfg_bitrate->textsize(14);
    if (num_of_bitrates == 0) {
        return;
    }
    if (codec == CHOICE_AAC) {
        rebuild_stream_aac_bitrate_choices();
        return;
    }

    fl_g->choice_cfg_bitrate->clear();
    int min_b = 0, max_b = 0;
    if (codec == CHOICE_MP3) {
        get_mp3_bitrate_bounds_for_sr(mp3_effective_samplerate(0), &min_b, &max_b);
    }
    else if (codec == CHOICE_OGG) {
        vorbis_bitrate_range(0, &min_b, &max_b);
    }
    for (int i = 0; i < num_of_bitrates; i++) {
        if (max_b > 0 && (bitrates[i] < min_b || bitrates[i] > max_b)) {
            continue;
        }
        char br[16];
        snprintf(br, sizeof(br), "%ik", bitrates[i]);
        fl_g->choice_cfg_bitrate->add(br);
    }
    /* Switching codecs keeps the main bitrate unchanged; the codec tab
       entries are ignored until the user explicitly selects a value there. */
    set_bitrate_choice_value(fl_g->choice_cfg_bitrate, codec, cfg.audio.bitrate);
}

void update_rec_bitrate_list(int codec)
{
    if (fl_g == NULL || fl_g->choice_rec_bitrate == NULL) {
        return;
    }
    int *bitrates = NULL;
    int num_of_bitrates = get_bitrate_list_for_codec(codec, &bitrates);
    fl_g->choice_rec_bitrate->textsize(14);
    if (num_of_bitrates == 0) {
        return;
    }
    if (codec == CHOICE_AAC) {
        rebuild_rec_aac_bitrate_choices();
        return;
    }

    fl_g->choice_rec_bitrate->clear();
    int min_b = 0, max_b = 0;
    if (codec == CHOICE_MP3) {
        get_mp3_bitrate_bounds_for_sr(mp3_effective_samplerate(1), &min_b, &max_b);
    }
    else if (codec == CHOICE_OGG) {
        vorbis_bitrate_range(1, &min_b, &max_b);
    }
    for (int i = 0; i < num_of_bitrates; i++) {
        if (max_b > 0 && (bitrates[i] < min_b || bitrates[i] > max_b)) {
            continue;
        }
        char br[16];
        snprintf(br, sizeof(br), "%ik", bitrates[i]);
        fl_g->choice_rec_bitrate->add(br);
    }
    set_bitrate_choice_value(fl_g->choice_rec_bitrate, codec, cfg.rec.bitrate);
}

static void refresh_one_codec_bitrate_widget(Fl_Input_Choice *ch, int codec, int profile, int bitrate, int allow_custom_text, int samplerate, int is_rec)
{
    if (ch == NULL) {
        return;
    }

    int *bitrates;
    int num_of_bitrates = get_bitrate_list_for_codec(codec, &bitrates);
    if (codec == CHOICE_MP3) {
        bitrate = normalize_mp3_bitrate_for_sr(samplerate, bitrate);
    }
    int vmin = 0, vmax = 0;
    if (codec == CHOICE_OGG) {
        vorbis_bitrate_range(is_rec, &vmin, &vmax);
    }
    fill_bitrate_choice_widget(ch, codec, profile, bitrate, 1, samplerate, 12, vmin, vmax);

    int idx = choice_index_for_bitrate_value(ch, bitrate);
    if (idx >= 0) {
        ch->value(idx);
    }
    else if (allow_custom_text || num_of_bitrates <= 0) {
        char br[32];
        snprintf(br, sizeof(br), "%ik", bitrate);
        ch->value(br);
    }
    else {
        int best = -1;
        int best_diff = 0;
        const Fl_Menu_Item *menu = ch->menubutton() ? ch->menubutton()->menu() : NULL;
        int count = ch->menubutton() ? ch->menubutton()->size() : 0;
        for (int i = 0; menu != NULL && i < count; i++) {
            int v = parse_bitrate_text(menu[i].label());
            if (v < 0) {
                continue;
            }
            int d = abs(v - bitrate);
            if (best < 0 || d < best_diff) {
                best = i;
                best_diff = d;
            }
        }
        if (best >= 0) {
            ch->value(best);
        }
        else {
            char br[32];
            snprintf(br, sizeof(br), "%ik", bitrate);
            ch->value(br);
        }
    }
    ch->redraw();
}

/* Refresh the main bitrate fields and the active codec tab field only.
   The codec tab fields keep their own value until the user changes them;
   switching codecs never copies a bitrate from one codec to another. */
void refresh_codec_bitrate_widgets(void)
{
    if (fl_g == NULL) {
        return;
    }
    int sc = stream_active_codec_idx();
    int rc = rec_active_codec_idx();

    rebuild_resampler_choices();

    static int codec_widgets_inited = 0;
    if (!codec_widgets_inited) {
        refresh_one_codec_bitrate_widget(fl_g->choice_stream_mp3_bitrate, CHOICE_MP3, cfg.aac_codec_stream.profile, cfg.audio.bitrate, 1, mp3_effective_samplerate(0), 0);
        refresh_one_codec_bitrate_widget(fl_g->choice_stream_ogg_bitrate, CHOICE_OGG, cfg.aac_codec_stream.profile, cfg.audio.bitrate, 1, 0, 0);
        refresh_one_codec_bitrate_widget(fl_g->choice_stream_opus_bitrate, CHOICE_OPUS, cfg.aac_codec_stream.profile, cfg.audio.bitrate, 1, 0, 0);
        refresh_one_codec_bitrate_widget(fl_g->choice_stream_aac_bitrate, CHOICE_AAC, cfg.aac_codec_stream.profile, cfg.audio.bitrate, 1, 0, 0);
        refresh_one_codec_bitrate_widget(fl_g->choice_rec_mp3_bitrate, CHOICE_MP3, cfg.aac_codec_rec.profile, cfg.rec.bitrate, 1, mp3_effective_samplerate(1), 1);
        refresh_one_codec_bitrate_widget(fl_g->choice_rec_ogg_bitrate, CHOICE_OGG, cfg.aac_codec_rec.profile, cfg.rec.bitrate, 1, 0, 1);
        refresh_one_codec_bitrate_widget(fl_g->choice_rec_opus_bitrate, CHOICE_OPUS, cfg.aac_codec_rec.profile, cfg.rec.bitrate, 1, 0, 1);
        refresh_one_codec_bitrate_widget(fl_g->choice_rec_aac_bitrate, CHOICE_AAC, cfg.aac_codec_rec.profile, cfg.rec.bitrate, 1, 0, 1);
        codec_widgets_inited = 1;
    }

    if (sc == CHOICE_AAC) {
        rebuild_stream_aac_bitrate_choices();
    }
    else if (fl_g->choice_cfg_bitrate != NULL &&
             (sc == CHOICE_MP3 || sc == CHOICE_OGG || sc == CHOICE_OPUS)) {
        set_bitrate_choice_value(fl_g->choice_cfg_bitrate, sc, cfg.audio.bitrate);
    }
    if (rc == CHOICE_AAC) {
        rebuild_rec_aac_bitrate_choices();
    }
    else if (fl_g->choice_rec_bitrate != NULL &&
             (rc == CHOICE_MP3 || rc == CHOICE_OGG || rc == CHOICE_OPUS)) {
        set_bitrate_choice_value(fl_g->choice_rec_bitrate, rc, cfg.rec.bitrate);
    }

    /* Sync the active codec field with the main field after a value change
       (never the fields of the other codecs). */
    Fl_Input_Choice *w = stream_codec_bitrate_widget(sc);
    if (w != NULL) {
        set_bitrate_choice_value(w, sc, cfg.audio.bitrate);
        w->redraw();
    }
    w = rec_codec_bitrate_widget(rc);
    if (w != NULL) {
        set_bitrate_choice_value(w, rc, cfg.rec.bitrate);
        w->redraw();
    }
}

/* Display-only synchronisation: selecting an MP3 VBR quality entry shows
   its approximate bitrate in the CBR bitrate field.  The stored bitrate and
   the encoder configuration are intentionally left untouched. */
void sync_mp3_cbr_bitrate_display(int is_rec, int bitrate)
{
    Fl_Input_Choice *ch = is_rec ? fl_g->choice_rec_mp3_bitrate : fl_g->choice_stream_mp3_bitrate;
    if (ch == NULL) {
        return;
    }
    fill_bitrate_choice_widget(ch, CHOICE_MP3, 0, bitrate, 1, mp3_effective_samplerate(is_rec));
    char br[16];
    snprintf(br, sizeof(br), "%ik", bitrate);
    ch->value(br);
    ch->redraw();
}
/* Display-only synchronisation for Vorbis VBR: selecting a quality entry
   shows its approximate bitrate in the Bitrate (CBR/ABR) field.  The stored
   bitrate and the encoder configuration are intentionally left untouched. */
void sync_vorbis_cbr_bitrate_display(int is_rec, int bitrate)
{
    Fl_Input_Choice *ch = is_rec ? fl_g->choice_rec_ogg_bitrate : fl_g->choice_stream_ogg_bitrate;
    if (ch == NULL || bitrate <= 0) {
        return;
    }
    fill_bitrate_choice_widget(ch, CHOICE_OGG, 0, bitrate, 1, 0, 12);
    char br[16];
    snprintf(br, sizeof(br), "%ik", bitrate);
    ch->value(br);
    ch->redraw();
}

void populate_midi_dev_list(void)
{
    int dev_count = 0;

    fl_g->choice_midi_dev->clear();
    fl_g->choice_midi_dev->add(_("Disabled"));
    fl_g->choice_midi_dev->value(0);

    midi_dev_t **dev_list = midi_get_devices(&dev_count);
    if (dev_list != NULL) {
        for (int i = 0; i < dev_count; i++) {
            if (dev_list[i] != NULL && dev_list[i]->name != NULL) {
                fl_g->choice_midi_dev->add(dev_list[i]->name);
            }
        }

        if (strcmp(cfg.midi.dev_name, "Disabled") != 0) {
            int dev_num = midi_get_dev_num_by_name(dev_list, cfg.midi.dev_name);
            if (dev_num >= 0) {
                fl_g->choice_midi_dev->value(dev_num + 1);
            }
        }
    }

    midi_free_device_list(dev_list);
}

int is_wayland_session(void)
{
#if !defined(WIN32) && !defined(__APPLE__)
    /* fl_display is the authoritative signal of which backend FLTK chose at
       runtime: non-NULL means the X11 backend (native X11 or XWayland via
       FLTK_BACKEND=x11), NULL means the Wayland backend. This must be read
       after the display has been opened; is_wayland_session() is only called
       from fill_cfg_widgets(), which runs after init_main_gui_and_audio()
       has opened the display via Fl::screen_xywh(). Env vars like
       XDG_SESSION_TYPE / WAYLAND_DISPLAY are intentionally NOT used: they
       describe the desktop session, not the backend FLTK selected, so they
       would wrongly report Wayland when the app is launched with
       FLTK_BACKEND=x11 inside a Wayland session. */
    if (fl_display == NULL) {
        return 1;
    }
#endif
    return 0;
}

static Fl_Group *stream_protocol_groups[6] = { NULL, NULL, NULL, NULL, NULL, NULL };
void sync_wav_bitdepth_widgets(int is_rec, int reset_pcm);
extern void update_stream_protocol_widgets(void);
static int lcd_is_idle = 1;

static void advanced_menu_item_hidden(Fl_Choice *ch, int idx, int hidden)
{
    if (ch == NULL) return;
    Fl_Menu_Item *menu = (Fl_Menu_Item *)ch->menu();
    if (menu == NULL) return;
    int n = 0;
    while (menu[n].text != NULL) n++;
    if (idx >= 0 && idx < n) {
        if (hidden) menu[idx].hide();
        else menu[idx].show();
    }
    ch->redraw();
}

void update_wav_streaming_gui(void)
{
    if (fl_g == NULL)
        return;

    int enabled = cfg.wav_codec_stream.enable_experimental_streaming ? 1 : 0;
    int pcm = (cfg.wav_codec_stream.codec == 0) ? 1 : 0;
    int pcm_fmp4_ok = (pcm &&
        (cfg.wav_codec_stream.float32 || cfg.wav_codec_stream.bit_depth != 8)) ? 1 : 0;
    int allow_hls_dash = (cfg.gui.option03 && pcm_fmp4_ok) ? 1 : 0;
    int locked = stream_ui_locked() ? 1 : 0;

    if (fl_g->check_stream_wav_enable != NULL) {
        fl_g->check_stream_wav_enable->value(enabled);
        if (!locked) fl_g->check_stream_wav_enable->activate();
        else fl_g->check_stream_wav_enable->deactivate();
        fl_g->check_stream_wav_enable->redraw();
    }
    if (fl_g->check_stream_wav_extra_codecs != NULL) {
        fl_g->check_stream_wav_extra_codecs->value(cfg.wav_codec_stream.enable_extra_codecs ? 1 : 0);
        if (!locked) fl_g->check_stream_wav_extra_codecs->activate();
        else fl_g->check_stream_wav_extra_codecs->deactivate();
        fl_g->check_stream_wav_extra_codecs->redraw();
    }
    if (fl_g->tab_stream_wav != NULL) {
        for (int i = 0; i < fl_g->tab_stream_wav->children(); i++) {
            Fl_Widget *c = fl_g->tab_stream_wav->child(i);
            if (c == NULL) continue;
            if (c == fl_g->check_stream_wav_enable) {
                c->show();
                continue;
            }
            if (enabled) c->show();
            else c->hide();
        }
        fl_g->tab_stream_wav->redraw();
    }
    if (fl_g->choice_stream_wav_codec != NULL) {
        Fl_Menu_Item *wm = (Fl_Menu_Item *)fl_g->choice_stream_wav_codec->menu();
        if (wm != NULL) {
            int n = 0;
            while (wm[n].text != NULL) n++;
            for (int i = 1; i < n; i++) {
                if (cfg.wav_codec_stream.enable_extra_codecs) wm[i].show();
                else wm[i].hide();
            }
            if (!cfg.wav_codec_stream.enable_extra_codecs) {
                cfg.wav_codec_stream.codec = 0;
                pcm = 1;
                pcm_fmp4_ok = (cfg.wav_codec_stream.float32 ||
                               cfg.wav_codec_stream.bit_depth != 8) ? 1 : 0;
                allow_hls_dash = (cfg.gui.option03 && pcm_fmp4_ok) ? 1 : 0;
                fl_g->choice_stream_wav_codec->value(0);
            }
            fl_g->choice_stream_wav_codec->redraw();
            /* Do not re-activate the bit depth radios while streaming/recording
               is active (deactivate_stream_ui_elements disabled them). */
            if (!locked)
                sync_wav_bitdepth_widgets(0, 0);
        }
    }

    /* HLS/DASH for PCM are experimental: visible only with option03 and
       only when the selected WAV payload maps to ipcm/fpcm (PCM 16/24/32
       bit or float32). Non-PCM codecs and 8-bit PCM stay classic-only. */
    if (!allow_hls_dash) {
        cfg.wav_codec_stream.proto_hls = 0;
        cfg.wav_codec_stream.proto_dash = 0;
    }
    if (!cfg.wav_codec_stream.proto_classic && !cfg.wav_codec_stream.proto_hls &&
        !cfg.wav_codec_stream.proto_dash) {
        cfg.wav_codec_stream.proto_classic = 1;
    }
    if (fl_g->check_stream_wav_classic != NULL) {
        fl_g->check_stream_wav_classic->value(cfg.wav_codec_stream.proto_classic ? 1 : 0);
        if (!locked) fl_g->check_stream_wav_classic->activate();
        else fl_g->check_stream_wav_classic->deactivate();
        fl_g->check_stream_wav_classic->redraw();
    }
    if (fl_g->check_stream_wav_hls != NULL) {
        fl_g->check_stream_wav_hls->value(cfg.wav_codec_stream.proto_hls ? 1 : 0);
        if (cfg.gui.option03 && enabled) fl_g->check_stream_wav_hls->show();
        else fl_g->check_stream_wav_hls->hide();
        if (!locked && allow_hls_dash && enabled) fl_g->check_stream_wav_hls->activate();
        else fl_g->check_stream_wav_hls->deactivate();
        fl_g->check_stream_wav_hls->redraw();
    }
    if (fl_g->check_stream_wav_dash != NULL) {
        fl_g->check_stream_wav_dash->value(cfg.wav_codec_stream.proto_dash ? 1 : 0);
        if (cfg.gui.option03 && enabled) fl_g->check_stream_wav_dash->show();
        else fl_g->check_stream_wav_dash->hide();
        if (!locked && allow_hls_dash && enabled) fl_g->check_stream_wav_dash->activate();
        else fl_g->check_stream_wav_dash->deactivate();
        fl_g->check_stream_wav_dash->redraw();
    }
    if (fl_g->group_stream_wav_endianness != NULL) {
        if (enabled && pcm) fl_g->group_stream_wav_endianness->show();
        else fl_g->group_stream_wav_endianness->hide();
        fl_g->group_stream_wav_endianness->redraw();
    }
    if (fl_g->choice_stream_wav_endianness != NULL) {
        fl_g->choice_stream_wav_endianness->value(cfg.wav_codec_stream.pcm_endianness ? 1 : 0);
        if (!locked && enabled && pcm) fl_g->choice_stream_wav_endianness->activate();
        else fl_g->choice_stream_wav_endianness->deactivate();
        fl_g->choice_stream_wav_endianness->redraw();
    }
    if (fl_g->window_stream_codec_settings != NULL)
        fl_g->window_stream_codec_settings->redraw();
}

void update_advanced_options_gui(void)
{
    if (fl_g == NULL)
        return;

    if (fl_g->group_cfg_donate != NULL) {
        if (cfg.gui.option02 && fl_g->Settings != NULL &&
            fl_g->group_cfg_donate->visible()) {
            fl_g->Settings->value(fl_g->Settings->child(0));
        }
        if (Fl_Uniform_Tabs *tabs = dynamic_cast<Fl_Uniform_Tabs *>(fl_g->Settings)) {
            tabs->set_tab_hidden(fl_g->group_cfg_donate, cfg.gui.option02 != 0);
        }
    }

    if (fl_g->group_cfg_updates != NULL && fl_g->check_update_at_startup != NULL) {
        if (cfg.gui.option01) {
            cfg.main.check_for_update = 0;
            fl_g->check_update_at_startup->value(0);
            fl_g->group_cfg_updates->deactivate();
        }
        else {
            fl_g->group_cfg_updates->activate();
            fl_g->check_update_at_startup->value(cfg.main.check_for_update);
        }
    }

    /* Experimental protocols are only the entries marked "experimental" in
       the codec pages (AAC HLS/DASH and Vorbis HLS). All other protocols,
       especially classic and HLS for the non-experimental codecs, stay
       available because this is the HLS mod build. */
    if (!cfg.gui.option03) {
        cfg.aac_codec_stream.proto_hls = 0;
        cfg.aac_codec_stream.proto_dash = 0;
        if (!cfg.aac_codec_stream.proto_classic)
            cfg.aac_codec_stream.proto_classic = 1;
        cfg.vorbis_codec_stream.proto_hls = 0;
        if (!cfg.vorbis_codec_stream.proto_classic && !cfg.vorbis_codec_stream.proto_dash)
            cfg.vorbis_codec_stream.proto_classic = 1;
    }
    if (fl_g->check_stream_aac_hls != NULL) {
        if (cfg.gui.option03) fl_g->check_stream_aac_hls->show();
        else fl_g->check_stream_aac_hls->hide();
    }
    if (fl_g->check_stream_aac_dash != NULL) {
        if (cfg.gui.option03) fl_g->check_stream_aac_dash->show();
        else fl_g->check_stream_aac_dash->hide();
    }
    if (fl_g->check_stream_vorbis_hls != NULL) {
        if (cfg.gui.option03) fl_g->check_stream_vorbis_hls->show();
        else fl_g->check_stream_vorbis_hls->hide();
    }
    update_stream_protocol_widgets();
    update_wav_streaming_gui();

    if (fl_g->sponsor_logo != NULL) {
        if (cfg.gui.option04) fl_g->sponsor_logo->hide();
        else if (lcd_is_idle) fl_g->sponsor_logo->show();
        fl_g->sponsor_logo->redraw();
    }

    if (fl_g->Settings != NULL)
        fl_g->Settings->redraw();
    if (fl_g->window_cfg != NULL)
        fl_g->window_cfg->redraw();
}

void fill_cfg_widgets(void)
{
    int i;
    int stream_codec_idx = 0;
    int rec_codec_idx = 0;

#ifndef HAVE_LIBFDK_AAC
    fl_g->menu_item_cfg_aac->hide();
    fl_g->menu_item_rec_aac->hide();
    Fl::check();
#endif

    // fill the main section
    fl_g->choice_cfg_dev->textsize(14);
    fl_g->choice_cfg_dev2->textsize(14);

    fl_g->choice_cfg_dev2->add(_("None"));
    for (i = 0; i < cfg.audio.dev_count; i++) {
        unsigned long dev_name_len = strlen(cfg.audio.pcm_list[i]->name) + 10;
        char *dev_name = (char *)malloc(dev_name_len);

        snprintf(dev_name, dev_name_len, "%d: %s", i, cfg.audio.pcm_list[i]->name);
        fl_g->choice_cfg_dev->add(dev_name);
        fl_g->choice_cfg_dev2->add(dev_name);
        free(dev_name);
    }

    fl_g->choice_cfg_dev->value(cfg.audio.dev_num);
    fl_g->choice_cfg_dev2->value(cfg.audio.dev2_num + 1);

    fl_g->choice_cfg_act_srv->clear();
    fl_g->choice_cfg_act_srv->redraw();
    for (i = 0; i < cfg.main.num_of_srv; i++) {
        fl_g->choice_cfg_act_srv->add(cfg.srv[i]->name);
    }

    if (cfg.main.num_of_srv > 0) {
        fl_g->button_cfg_edit_srv->activate();
        fl_g->button_cfg_del_srv->activate();
        fl_g->choice_cfg_act_srv->activate();
    }
    else {
        fl_g->button_cfg_edit_srv->deactivate();
        fl_g->button_cfg_del_srv->deactivate();
        fl_g->choice_cfg_act_srv->deactivate();
    }

    fl_g->choice_cfg_act_icy->clear();
    fl_g->choice_cfg_act_icy->redraw();
    for (i = 0; i < cfg.main.num_of_icy; i++)
        fl_g->choice_cfg_act_icy->add(cfg.icy[i]->name);

    if (cfg.main.num_of_icy > 0) {
        fl_g->button_cfg_edit_icy->activate();
        fl_g->button_cfg_del_icy->activate();
        fl_g->choice_cfg_act_icy->activate();
    }
    else {
        fl_g->button_cfg_edit_icy->deactivate();
        fl_g->button_cfg_del_icy->deactivate();
        fl_g->choice_cfg_act_icy->deactivate();
    }

    fl_g->choice_cfg_act_srv->value(cfg.selected_srv);
    fl_g->choice_cfg_act_icy->value(cfg.selected_icy);

    fl_g->check_cfg_connect->value(cfg.main.connect_at_startup);
    fl_g->check_cfg_force_reconnecting->value(cfg.main.force_reconnecting);

    fl_g->input_log_filename->value(cfg.main.log_file);

    fl_g->check_update_at_startup->value(cfg.main.check_for_update);

    fl_g->check_start_agent->value(cfg.main.start_agent);
    fl_g->check_minimize_to_tray->value(cfg.main.minimize_to_tray);

    // fill the audio section
    if (!strcmp(cfg.audio.codec, "mp3")) {
        stream_codec_idx = CHOICE_MP3;
    }
    else if (!strcmp(cfg.audio.codec, "ogg")) {
        stream_codec_idx = CHOICE_OGG;
    }
    else if (!strcmp(cfg.audio.codec, "opus")) {
        stream_codec_idx = CHOICE_OPUS;
    }
    else if (!strcmp(cfg.audio.codec, "aac")) {
        stream_codec_idx = CHOICE_AAC;
    }
    else if (!strcmp(cfg.audio.codec, "flac")) {
        stream_codec_idx = CHOICE_FLAC;
        fl_g->choice_cfg_bitrate->hide();
    }
    else if (!strcmp(cfg.audio.codec, "wav")) {
        stream_codec_idx = CHOICE_WAV;
        fl_g->choice_cfg_bitrate->hide();
    }

    fl_g->choice_cfg_codec->value(codec_cfg_to_ui(stream_codec_idx));
    update_stream_bitrate_list(stream_codec_idx);
    set_bitrate_choice_value(fl_g->choice_cfg_bitrate, stream_codec_idx, cfg.audio.bitrate);

    if (cfg.audio.dev_remember == REMEMBER_BY_ID) {
        fl_g->radio_cfg_ID->setonly();
    }
    else {
        fl_g->radio_cfg_name->setonly();
    }

    if (cfg.audio.channel == 1) {
        fl_g->choice_cfg_channel->value(0);
    }
    else {
        fl_g->choice_cfg_channel->value(1);
    }

    fl_g->input_cfg_present_level->value(-cfg.audio.signal_level);
    fl_g->input_cfg_absent_level->value(-cfg.audio.silence_level);
    fl_g->check_cfg_disable_signal_detection->value(cfg.audio.disable_signal_detection);

    fl_g->input_cfg_buffer->value(cfg.audio.buffer_ms);

    fl_g->choice_cfg_resample_mode->value(cfg.audio.resample_mode);

    // Fill stream section
    char delay[32];
    fl_g->choice_cfg_song_delay->textsize(14);
    for (int i = 0; i < 11; i++) {
        snprintf(delay, sizeof(delay), _("%d seconds"), 2 * i);
        fl_g->choice_cfg_song_delay->add(delay);
    }
    fl_g->check_song_update_active->value(cfg.main.song_update);
    fl_g->check_read_last_line->value(cfg.main.read_last_line);
    fl_g->choice_cfg_song_delay->value(cfg.main.song_delay / 2);

    fl_g->check_cfg_update_from_url->value(cfg.main.song_update_url_active);
    fl_g->input_cfg_url_update_song_interval->value(cfg.main.song_update_url_interval);
    fl_g->input_cfg_song_url->value(cfg.main.song_update_url);

    fl_g->input_cfg_song_file->value(cfg.main.song_path);
    fl_g->input_cfg_signal->value(cfg.main.signal_threshold);
    fl_g->input_cfg_silence->value(cfg.main.silence_threshold);
    fl_g->check_stream_signal->value(cfg.main.signal_detection);
    fl_g->check_stream_silence->value(cfg.main.silence_detection);

    fl_g->input_cfg_reconnect_delay->value(cfg.main.reconnect_delay);

    fl_g->input_cfg_song_prefix->value(cfg.main.song_prefix);
    fl_g->input_cfg_song_suffix->value(cfg.main.song_suffix);

#if __APPLE__ && __MACH__
    fl_g->choice_cfg_app->add("iTunes\\/Music");
    fl_g->choice_cfg_app->add("Spotify");
    fl_g->choice_cfg_app->add("VOX");
    fl_g->check_cfg_use_app->value(cfg.main.app_update);
    fl_g->choice_cfg_app->value(cfg.main.app_update_service);
    if (cfg.main.app_artist_title_order == APP_ARTIST_FIRST) {
        fl_g->radio_cfg_artist_title->setonly();
    }
    else {
        fl_g->radio_cfg_title_artist->setonly();
    }
#elif (__linux__ || __FreeBSD__) && HAVE_DBUS
    fl_g->choice_cfg_app->add("Rhythmbox");
    fl_g->choice_cfg_app->add("Banshee");
    fl_g->choice_cfg_app->add("Clementine");
    fl_g->choice_cfg_app->add("Spotify");
    fl_g->choice_cfg_app->add("Cantata");
    fl_g->choice_cfg_app->add("Strawberry");
    fl_g->choice_cfg_app->add("Plexamp");
    fl_g->check_cfg_use_app->value(cfg.main.app_update);
    fl_g->choice_cfg_app->value(cfg.main.app_update_service);
    if (cfg.main.app_artist_title_order == APP_ARTIST_FIRST) {
        fl_g->radio_cfg_artist_title->setonly();
    }
    else {
        fl_g->radio_cfg_title_artist->setonly();
    }
#elif WIN32
    fl_g->choice_cfg_app->add(_("Not supported on Windows"));
    fl_g->choice_cfg_app->value(0);
    fl_g->check_cfg_use_app->value(0);
    fl_g->check_cfg_use_app->deactivate();
    fl_g->choice_cfg_app->deactivate();
    fl_g->radio_cfg_artist_title->deactivate();
    fl_g->radio_cfg_title_artist->deactivate();
#endif

    // fill the record section
    fl_g->input_rec_filename->value(cfg.rec.filename);
    fl_g->input_rec_folder->value(cfg.rec.folder);
    fl_g->input_rec_split_time->value(cfg.rec.split_time);

    if (!strcmp(cfg.rec.codec, "mp3")) {
        rec_codec_idx = CHOICE_MP3;
    }
    else if (!strcmp(cfg.rec.codec, "ogg")) {
        rec_codec_idx = CHOICE_OGG;
    }
    else if (!strcmp(cfg.rec.codec, "opus")) {
        rec_codec_idx = CHOICE_OPUS;
    }
    else if (!strcmp(cfg.rec.codec, "aac")) {
        rec_codec_idx = CHOICE_AAC;
    }
    else if (!strcmp(cfg.rec.codec, "flac")) {
        rec_codec_idx = CHOICE_FLAC;
        fl_g->choice_rec_bitrate->hide();
    }
    else { // wav
        rec_codec_idx = CHOICE_WAV;
        fl_g->choice_rec_bitrate->hide();
    }

    fl_g->choice_rec_codec->value(codec_cfg_to_ui(rec_codec_idx));
    update_rec_bitrate_list(rec_codec_idx);
    set_bitrate_choice_value(fl_g->choice_rec_bitrate, rec_codec_idx, cfg.rec.bitrate);

    if (cfg.rec.start_rec) {
        fl_g->check_cfg_auto_start_rec->value(1);
    }
    else {
        fl_g->check_cfg_auto_start_rec->value(0);
    }

    if (cfg.rec.stop_rec) {
        fl_g->check_cfg_auto_stop_rec->value(1);
    }
    else {
        fl_g->check_cfg_auto_stop_rec->value(0);
    }

    if (cfg.rec.rec_after_launch) {
        fl_g->check_cfg_rec_after_launch->value(1);
    }
    else {
        fl_g->check_cfg_rec_after_launch->value(0);
    }

    if (cfg.rec.overwrite_files) {
        fl_g->check_cfg_overwrite_existing_files->value(1);
    }
    else {
        fl_g->check_cfg_overwrite_existing_files->value(0);
    }

    if (cfg.rec.sync_to_hour) {
        fl_g->check_sync_to_full_hour->value(1);
    }
    else {
        fl_g->check_sync_to_full_hour->value(0);
    }

    fl_g->check_rec_confirm_stop->value(cfg.rec.confirm_stop ? 1 : 0);
    fl_g->check_stream_confirm_stop->value(cfg.audio.confirm_stop ? 1 : 0);

    fl_g->input_rec_signal->value(cfg.rec.signal_threshold);
    fl_g->input_rec_silence->value(cfg.rec.silence_threshold);
    fl_g->check_rec_signal->value(cfg.rec.signal_detection);
    fl_g->check_rec_silence->value(cfg.rec.silence_detection);

    // fill the ssl/tls section
    fl_g->input_tls_cert_file->value(cfg.tls.cert_file);
    fl_g->input_tls_cert_dir->value(cfg.tls.cert_dir);

    update_samplerates_list();
    update_channel_lists();

    // fill the DSP section
    fl_g->check_stream_eq->value(cfg.dsp.equalizer_stream);
    fl_g->check_rec_eq->value(cfg.dsp.equalizer_rec);

    int choice_eq_idx;
    if (strcmp(cfg.dsp.eq_preset, "Manual") == 0) {
        choice_eq_idx = 0;
    }
    else {
        choice_eq_idx = fl_g->choice_eq_preset->find_index(cfg.dsp.eq_preset);
    }
    fl_g->choice_eq_preset->value(choice_eq_idx);
    fl_g->choice_eq_preset->do_callback();

    fl_g->check_stream_drc->value(cfg.dsp.compressor_stream);
    fl_g->check_rec_drc->value(cfg.dsp.compressor_rec);
    fl_g->check_aggressive_mode->value(cfg.dsp.aggressive_mode);

    slider_threshold_cb(cfg.dsp.threshold);
    fl_g->thresholdSlider->value(cfg.dsp.threshold);

    slider_ratio_cb(cfg.dsp.ratio);
    fl_g->ratioSlider->value(cfg.dsp.ratio);

    slider_attack_cb(cfg.dsp.attack);
    fl_g->attackSlider->value(cfg.dsp.attack);

    slider_release_cb(cfg.dsp.release);
    fl_g->releaseSlider->value(cfg.dsp.release);

    slider_makeup_cb(cfg.dsp.makeup_gain);
    fl_g->makeupSlider->value(cfg.dsp.makeup_gain);

    // fill audio mixer
    slider_mixer_primary_device_cb(util_factor_to_db(cfg.mixer.primary_device_gain), (void *)CB_CALLED_BY_CODE);
    fl_g->slider_mixer_primary_device->value(util_factor_to_db(cfg.mixer.primary_device_gain));

    slider_mixer_secondary_device_cb(util_factor_to_db(cfg.mixer.secondary_device_gain), (void *)CB_CALLED_BY_CODE);
    fl_g->slider_mixer_secondary_device->value(util_factor_to_db(cfg.mixer.secondary_device_gain));

    slider_mixer_streaming_gain_cb(util_factor_to_db(cfg.mixer.streaming_gain), (void *)CB_CALLED_BY_CODE);
    fl_g->slider_mixer_streaming_gain->value(util_factor_to_db(cfg.mixer.streaming_gain));

    slider_mixer_recording_gain_cb(util_factor_to_db(cfg.mixer.recording_gain), (void *)CB_CALLED_BY_CODE);
    fl_g->slider_mixer_recording_gain->value(util_factor_to_db(cfg.mixer.recording_gain));

    slider_mixer_cross_fader_cb(cfg.mixer.cross_fader, (void *)CB_CALLED_BY_CODE);
    fl_g->slider_mixer_cross_fader->value(cfg.mixer.cross_fader);

    fl_g->button_mixer_mute_primary_device->value(cfg.mixer.primary_device_muted);
    fl_g->button_mixer_mute_primary_device->do_callback();
    fl_g->button_mixer_mute_secondary_device->value(cfg.mixer.secondary_device_muted);
    fl_g->button_mixer_mute_secondary_device->do_callback();

    // fill the GUI section
    fl_g->button_gui_bg_color->color(cfg.main.bg_color, fl_lighter((Fl_Color)cfg.main.bg_color));
    fl_g->button_gui_text_color->color(cfg.main.txt_color, fl_lighter((Fl_Color)cfg.main.txt_color));
    fl_g->check_gui_attach->value(cfg.gui.attach);
    fl_g->check_gui_ontop->value(cfg.gui.ontop);
    if (is_wayland_session() == 1) {
        /* "Stay always on top" is an X11/EWMH feature that Wayland
           compositors do not expose to unprivileged clients, so the
           checkbox is hidden and the call is skipped to avoid a no-op
           (and previously a crash) on Wayland. */
        fl_g->check_gui_ontop->deactivate();
        fl_g->check_gui_ontop->tooltip(_("Not support on Wayland"));
        cfg.gui.ontop = 0;
    }
    else if (cfg.gui.ontop) {
        fl_g->window_main->stay_on_top(1);
        fl_g->window_cfg->stay_on_top(1);
    }
    fl_g->check_gui_hide_log_window->value(cfg.gui.hide_log_window);
    fl_g->check_gui_disable_log->value(cfg.main.disable_log);
    fl_g->check_gui_crash_logger->value(cfg.gui.crash_logger ? 0 : 1);
    fl_g->check_advanced_option01->value(cfg.gui.option01 ? 1 : 0);
    fl_g->check_advanced_option02->value(cfg.gui.option02 ? 1 : 0);
    fl_g->check_advanced_option03->value(cfg.gui.option03 ? 1 : 0);
    fl_g->check_advanced_option04->value(cfg.gui.option04 ? 1 : 0);
    update_advanced_options_gui();
    fl_g->check_gui_remember_pos->value(cfg.gui.remember_pos);

    fl_g->check_gui_lcd_auto->value(cfg.gui.lcd_auto);

    fl_g->check_gui_start_minimized->value(cfg.gui.start_minimized);

    fl_g->check_gui_disable_gain_slider->value(cfg.gui.disable_gain_slider);
    fl_g->check_gui_disable_gain_slider->do_callback();

    fl_g->check_gui_show_listeners->value(cfg.gui.show_listeners);
    if (cfg.gui.listeners_update_rate < 1) cfg.gui.listeners_update_rate = 1;
    if (cfg.gui.listeners_update_rate > 999) cfg.gui.listeners_update_rate = 999;
    fl_g->input_gui_listeners_update_rate->value(cfg.gui.listeners_update_rate);

    fl_g->choice_gui_language->value(lang_str_to_id(cfg.gui.lang_str));

    if (cfg.gui.vu_mode != VU_MODE_GRADIENT)
        cfg.gui.vu_mode = VU_MODE_SOLID;
    fl_g->choice_gui_vu_mode->value(cfg.gui.vu_mode == VU_MODE_GRADIENT ? 0 : 1);

    fl_g->button_gui_vu_low_color->color(cfg.gui.vu_low_color, fl_lighter((Fl_Color)cfg.gui.vu_low_color));
    fl_g->button_gui_vu_mid_color->color(cfg.gui.vu_mid_color, fl_lighter((Fl_Color)cfg.gui.vu_mid_color));
    fl_g->button_gui_vu_high_color->color(cfg.gui.vu_high_color, fl_lighter((Fl_Color)cfg.gui.vu_high_color));
    fl_g->input_gui_vu_mid_range_start->value(cfg.gui.vu_mid_range_start);
    fl_g->input_gui_vu_high_range_start->value(cfg.gui.vu_high_range_start);

    fl_g->check_gui_always_show_vu_tabs->value(cfg.gui.always_show_vu_tabs);
    fl_g->check_gui_always_show_vu_tabs->do_callback();

    if (strlen(cfg.gui.window_title) > 0) {
        fl_g->input_gui_window_title->value(cfg.gui.window_title);
        fl_g->window_main->label(cfg.gui.window_title);
    }

#if defined(BUTT_HAS_SCREEN_SCALING)
    if (cfg.gui.screen_scale > 0) {
        fl_g->spinner_gui_screen_scale->value(cfg.gui.screen_scale);
        float factor = (float)cfg.gui.screen_scale / 100.0f;
        for (int s = 0; s < Fl::screen_count(); s++) {
            Fl::screen_scale(s, factor);
        }
    }
    else {
        // No scaling configured yet: Set the spinner from the current
        // system scaling factor of the screen the main window is on.
        int s = Fl::screen_num(fl_g->window_main->x(), fl_g->window_main->y());
        if (s < 0) {
            s = 0;
        }
        float factor = Fl::screen_scale(s);
        if (factor <= 0.0f) {
            factor = 1.0f;
        }
        int percent = (int)(factor * 100.0f + 0.5f);
        if (percent < 25) {
            percent = 25;
        }
        if (percent > 300) {
            percent = 300;
        }
        fl_g->spinner_gui_screen_scale->value(percent);
    }
#else
    // FLTK < 1.4 has no screen-scaling API: disable the control and let
    // the user know why it is not adjustable.
    fl_g->spinner_gui_screen_scale->deactivate();
    fl_g->spinner_gui_screen_scale->tooltip(_("Only available in FLTK 1.4.x"));
#endif

    // fill mp3 codec settings section

    fl_g->choice_stream_mp3_enc_quality->value(cfg.mp3_codec_stream.enc_quality);
    fl_g->choice_stream_mp3_stereo_mode->value(cfg.mp3_codec_stream.stereo_mode);
    fl_g->choice_stream_mp3_bitrate_mode->value(mp3_mode_cfg_to_ui(cfg.mp3_codec_stream.bitrate_mode));
    set_mp3_vbr_quality_choice_value(fl_g->choice_stream_mp3_vbr_quality, cfg.mp3_codec_stream.vbr_quality,
                                     cfg.audio.channel, mp3_effective_samplerate(0));
    fl_g->check_stream_mp3_force_min_bitrate->value(cfg.mp3_codec_stream.vbr_force_min_bitrate);
    if (fl_g->check_stream_mp3_vbr_old != NULL) {
        fl_g->check_stream_mp3_vbr_old->value(cfg.mp3_codec_stream.vbr_old ? 1 : 0);
    }
    fl_g->check_stream_mp3_activate_lowpass_freq->value(cfg.mp3_codec_stream.lowpass_freq_active);
    fl_g->input_stream_mp3_lowpass_freq->value(cfg.mp3_codec_stream.lowpass_freq);
    fl_g->check_stream_mp3_activate_lowpass_width->value(cfg.mp3_codec_stream.lowpass_width_active);
    fl_g->input_stream_mp3_lowpass_width->value(cfg.mp3_codec_stream.lowpass_width);
    fl_g->check_stream_mp3_activate_highpass_freq->value(cfg.mp3_codec_stream.highpass_freq_active);
    fl_g->input_stream_mp3_highpass_freq->value(cfg.mp3_codec_stream.highpass_freq);
    fl_g->check_stream_mp3_activate_highpass_width->value(cfg.mp3_codec_stream.highpass_width_active);
    fl_g->input_stream_mp3_highpass_width->value(cfg.mp3_codec_stream.highpass_width);

    cfg.mp3_codec_stream.lowpass_freq_active > 0 ? fl_g->input_stream_mp3_lowpass_freq->activate() : fl_g->input_stream_mp3_lowpass_freq->deactivate();
    cfg.mp3_codec_stream.lowpass_width_active > 0 ? fl_g->input_stream_mp3_lowpass_width->activate() : fl_g->input_stream_mp3_lowpass_width->deactivate();
    cfg.mp3_codec_stream.highpass_freq_active > 0 ? fl_g->input_stream_mp3_highpass_freq->activate() : fl_g->input_stream_mp3_highpass_freq->deactivate();
    cfg.mp3_codec_stream.highpass_width_active > 0 ? fl_g->input_stream_mp3_highpass_width->activate() : fl_g->input_stream_mp3_highpass_width->deactivate();

    switch (cfg.mp3_codec_stream.resampling_freq) {
    case CHOICE_MP3_RESAMPLING_DISABLED:
        fl_g->choice_stream_mp3_resampling_freq->value(CHOICE_MP3_RESAMPLING_DISABLED);
        break;
    case 8000:
        fl_g->choice_stream_mp3_resampling_freq->value(CHOICE_MP3_RESAMPLING_8000);
        break;
    case 11025:
        fl_g->choice_stream_mp3_resampling_freq->value(CHOICE_MP3_RESAMPLING_11025);
        break;
    case 12000:
        fl_g->choice_stream_mp3_resampling_freq->value(CHOICE_MP3_RESAMPLING_12000);
        break;
    case 16000:
        fl_g->choice_stream_mp3_resampling_freq->value(CHOICE_MP3_RESAMPLING_16000);
        break;
    case 22050:
        fl_g->choice_stream_mp3_resampling_freq->value(CHOICE_MP3_RESAMPLING_22050);
        break;
    case 24000:
        fl_g->choice_stream_mp3_resampling_freq->value(CHOICE_MP3_RESAMPLING_24000);
        break;
    case 32000:
        fl_g->choice_stream_mp3_resampling_freq->value(CHOICE_MP3_RESAMPLING_32000);
        break;
    case 44100:
        fl_g->choice_stream_mp3_resampling_freq->value(CHOICE_MP3_RESAMPLING_44100);
        break;
    case 48000:
        fl_g->choice_stream_mp3_resampling_freq->value(CHOICE_MP3_RESAMPLING_48000);
        break;
    default:
        fl_g->choice_stream_mp3_resampling_freq->value(CHOICE_MP3_RESAMPLING_DISABLED);
    }

    fl_g->choice_rec_mp3_enc_quality->value(cfg.mp3_codec_rec.enc_quality);
    fl_g->choice_rec_mp3_stereo_mode->value(cfg.mp3_codec_rec.stereo_mode);
    fl_g->choice_rec_mp3_bitrate_mode->value(mp3_mode_cfg_to_ui(cfg.mp3_codec_rec.bitrate_mode));
    set_mp3_vbr_quality_choice_value(fl_g->choice_rec_mp3_vbr_quality, cfg.mp3_codec_rec.vbr_quality,
                                     cfg.audio.channel, mp3_effective_samplerate(1));
    refresh_mp3_vbr_limits();
    fl_g->check_rec_mp3_force_min_bitrate->value(cfg.mp3_codec_rec.vbr_force_min_bitrate);
    if (fl_g->check_rec_mp3_vbr_old != NULL) {
        fl_g->check_rec_mp3_vbr_old->value(cfg.mp3_codec_rec.vbr_old ? 1 : 0);
    }
    fl_g->check_rec_mp3_activate_lowpass_freq->value(cfg.mp3_codec_rec.lowpass_freq_active);
    fl_g->input_rec_mp3_lowpass_freq->value(cfg.mp3_codec_rec.lowpass_freq);
    fl_g->check_rec_mp3_activate_lowpass_width->value(cfg.mp3_codec_rec.lowpass_width_active);
    fl_g->input_rec_mp3_lowpass_width->value(cfg.mp3_codec_rec.lowpass_width);
    fl_g->check_rec_mp3_activate_highpass_freq->value(cfg.mp3_codec_rec.highpass_freq_active);
    fl_g->input_rec_mp3_highpass_freq->value(cfg.mp3_codec_rec.highpass_freq);
    fl_g->check_rec_mp3_activate_highpass_width->value(cfg.mp3_codec_rec.highpass_width_active);
    fl_g->input_rec_mp3_highpass_width->value(cfg.mp3_codec_rec.highpass_width);

    cfg.mp3_codec_rec.lowpass_freq_active > 0 ? fl_g->input_rec_mp3_lowpass_freq->activate() : fl_g->input_rec_mp3_lowpass_freq->deactivate();
    cfg.mp3_codec_rec.lowpass_width_active > 0 ? fl_g->input_rec_mp3_lowpass_width->activate() : fl_g->input_rec_mp3_lowpass_width->deactivate();
    cfg.mp3_codec_rec.highpass_freq_active > 0 ? fl_g->input_rec_mp3_highpass_freq->activate() : fl_g->input_rec_mp3_highpass_freq->deactivate();
    cfg.mp3_codec_rec.highpass_width_active > 0 ? fl_g->input_rec_mp3_highpass_width->activate() : fl_g->input_rec_mp3_highpass_width->deactivate();

    switch (cfg.mp3_codec_rec.resampling_freq) {
    case CHOICE_MP3_RESAMPLING_DISABLED:
        fl_g->choice_rec_mp3_resampling_freq->value(CHOICE_MP3_RESAMPLING_DISABLED);
        break;
    case 8000:
        fl_g->choice_rec_mp3_resampling_freq->value(CHOICE_MP3_RESAMPLING_8000);
        break;
    case 11025:
        fl_g->choice_rec_mp3_resampling_freq->value(CHOICE_MP3_RESAMPLING_11025);
        break;
    case 12000:
        fl_g->choice_rec_mp3_resampling_freq->value(CHOICE_MP3_RESAMPLING_12000);
        break;
    case 16000:
        fl_g->choice_rec_mp3_resampling_freq->value(CHOICE_MP3_RESAMPLING_16000);
        break;
    case 22050:
        fl_g->choice_rec_mp3_resampling_freq->value(CHOICE_MP3_RESAMPLING_22050);
        break;
    case 24000:
        fl_g->choice_rec_mp3_resampling_freq->value(CHOICE_MP3_RESAMPLING_24000);
        break;
    case 32000:
        fl_g->choice_rec_mp3_resampling_freq->value(CHOICE_MP3_RESAMPLING_32000);
        break;
    case 44100:
        fl_g->choice_rec_mp3_resampling_freq->value(CHOICE_MP3_RESAMPLING_44100);
        break;
    case 48000:
        fl_g->choice_rec_mp3_resampling_freq->value(CHOICE_MP3_RESAMPLING_48000);
        break;
    default:
        fl_g->choice_rec_mp3_resampling_freq->value(CHOICE_MP3_RESAMPLING_DISABLED);
    }

    // fill vorbis codec settings section
    int *bitrates;
    int num_of_bitrates = get_bitrate_list_for_codec(CHOICE_OGG, &bitrates);
    char br[8];

    fl_g->choice_stream_vorbis_vbr_min_bitrate->clear();
    fl_g->choice_stream_vorbis_vbr_max_bitrate->clear();
    fl_g->choice_rec_vorbis_vbr_min_bitrate->clear();
    fl_g->choice_rec_vorbis_vbr_max_bitrate->clear();
    fl_g->choice_stream_vorbis_vbr_min_bitrate->textsize(12);
    fl_g->choice_stream_vorbis_vbr_max_bitrate->textsize(12);
    fl_g->choice_rec_vorbis_vbr_min_bitrate->textsize(12);
    fl_g->choice_rec_vorbis_vbr_max_bitrate->textsize(12);
    fl_g->choice_stream_vorbis_vbr_min_bitrate->add("Auto");
    fl_g->choice_stream_vorbis_vbr_max_bitrate->add("Auto");
    fl_g->choice_rec_vorbis_vbr_min_bitrate->add("Auto");
    fl_g->choice_rec_vorbis_vbr_max_bitrate->add("Auto");
    for (int i = 0; i < num_of_bitrates; i++) {
        snprintf(br, sizeof(br), "%ik", bitrates[i]);
        fl_g->choice_stream_vorbis_vbr_min_bitrate->add(br);
        fl_g->choice_stream_vorbis_vbr_max_bitrate->add(br);
        fl_g->choice_rec_vorbis_vbr_min_bitrate->add(br);
        fl_g->choice_rec_vorbis_vbr_max_bitrate->add(br);
    }
    fl_g->choice_stream_vorbis_bitrate_mode->value(vorbis_mode_to_menu(cfg.vorbis_codec_stream.bitrate_mode));
    set_vorbis_vbr_quality_value(fl_g->choice_stream_vorbis_vbr_quality, cfg.vorbis_codec_stream.vbr_quality);
    if (cfg.vorbis_codec_stream.vbr_min_bitrate > 0) {
        fl_g->choice_stream_vorbis_vbr_min_bitrate->value(get_bitrate_index(CHOICE_OGG, cfg.vorbis_codec_stream.vbr_min_bitrate) + 1);
    }
    else {
        fl_g->choice_stream_vorbis_vbr_min_bitrate->value(0);
    }

    if (cfg.vorbis_codec_stream.vbr_max_bitrate > 0) {
        fl_g->choice_stream_vorbis_vbr_max_bitrate->value(get_bitrate_index(CHOICE_OGG, cfg.vorbis_codec_stream.vbr_max_bitrate) + 1);
    }
    else {
        fl_g->choice_stream_vorbis_vbr_max_bitrate->value(0);
    }

    fl_g->choice_rec_vorbis_bitrate_mode->value(vorbis_mode_to_menu(cfg.vorbis_codec_rec.bitrate_mode));
    set_vorbis_vbr_quality_value(fl_g->choice_rec_vorbis_vbr_quality, cfg.vorbis_codec_rec.vbr_quality);

    if (cfg.vorbis_codec_rec.vbr_min_bitrate > 0) {
        fl_g->choice_rec_vorbis_vbr_min_bitrate->value(get_bitrate_index(CHOICE_OGG, cfg.vorbis_codec_rec.vbr_min_bitrate) + 1);
    }
    else {
        fl_g->choice_rec_vorbis_vbr_min_bitrate->value(0);
    }

    if (cfg.vorbis_codec_rec.vbr_max_bitrate > 0) {
        fl_g->choice_rec_vorbis_vbr_max_bitrate->value(get_bitrate_index(CHOICE_OGG, cfg.vorbis_codec_rec.vbr_max_bitrate) + 1);
    }
    else {
        fl_g->choice_rec_vorbis_vbr_max_bitrate->value(0);
    }

    // fill opus codec settings section
    fl_g->choice_stream_opus_bitrate_mode->value(cfg.opus_codec_stream.bitrate_mode);
    fl_g->choice_stream_opus_quality->value(cfg.opus_codec_stream.quality);
    fl_g->choice_stream_opus_audio_type->value(cfg.opus_codec_stream.audio_type);
    fl_g->choice_stream_opus_bandwidth->value(cfg.opus_codec_stream.bandwidth);

    fl_g->choice_rec_opus_bitrate_mode->value(cfg.opus_codec_rec.bitrate_mode);
    fl_g->choice_rec_opus_quality->value(cfg.opus_codec_rec.quality);
    fl_g->choice_rec_opus_audio_type->value(cfg.opus_codec_rec.audio_type);
    fl_g->choice_rec_opus_bandwidth->value(cfg.opus_codec_rec.bandwidth);

    // fill aac codec settings section
    fl_g->choice_stream_aac_bitrate_mode->value(cfg.aac_codec_stream.bitrate_mode);
    fl_g->choice_stream_aac_afterburner->value(cfg.aac_codec_stream.afterburner);
    fl_g->choice_stream_aac_profile->value(cfg.aac_codec_stream.profile);
    fl_g->choice_stream_aac_vbr_level->value(cfg.aac_codec_stream.vbr_level);

    /* Legacy AAC can also be recorded in fragmented MP4; the saved choice is
       kept for every profile (xHE-AAC defaults to MP4 in the GUI). */
    fl_g->check_stream_aac_classic->value(cfg.aac_codec_stream.proto_classic);
    fl_g->check_stream_aac_hls->value(cfg.aac_codec_stream.proto_hls);
    fl_g->check_stream_aac_dash->value(cfg.aac_codec_stream.proto_dash);
    if (fl_g->check_stream_aac_mp4 != NULL) {
        fl_g->check_stream_aac_mp4->value(aac_stream_classic_fmp4_effective());
    }

    fl_g->choice_rec_aac_bitrate_mode->value(cfg.aac_codec_rec.bitrate_mode);
    fl_g->choice_rec_aac_afterburner->value(cfg.aac_codec_rec.afterburner);
    fl_g->choice_rec_aac_profile->value(cfg.aac_codec_rec.profile);
    fl_g->choice_rec_aac_vbr_level->value(cfg.aac_codec_rec.vbr_level);
    fl_g->check_rec_aac_mp4->value(cfg.rec.mp4_container);

    // fill flac codec settings section
    switch (cfg.flac_codec_stream.bit_depth) {
    case 16:
        fl_g->radio_stream_flac_bit_depth_16->setonly();
        break;
    case 24:
        fl_g->radio_stream_flac_bit_depth_24->setonly();
        break;
    default:
        fl_g->radio_stream_flac_bit_depth_16->setonly();
        break;
    }

    switch (cfg.flac_codec_rec.bit_depth) {
    case 16:
        fl_g->radio_rec_flac_bit_depth_16->setonly();
        break;
    case 24:
        fl_g->radio_rec_flac_bit_depth_24->setonly();
        break;
    default:
        fl_g->radio_rec_flac_bit_depth_16->setonly();
        break;
    }

#if __LITTLE_ENDIAN__ != 1 and __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#warning("24 bit wav recording has been disabled because it has not been tested on a big endian machine yet")
    fl_g->radio_rec_wav_bit_depth_24->hide();
#endif

    // fill wav codec settings section
    if (cfg.wav_codec_rec.float32) {
        if (fl_g->radio_rec_wav_bit_depth_f32 != NULL) {
            fl_g->radio_rec_wav_bit_depth_f32->setonly();
        }
        else {
            fl_g->radio_rec_wav_bit_depth_32->setonly();
        }
    }
    else {
        switch (cfg.wav_codec_rec.bit_depth) {
        case 8:
            if (fl_g->radio_rec_wav_bit_depth_u8 != NULL) {
                fl_g->radio_rec_wav_bit_depth_u8->setonly();
            }
            break;
        case 16:
            fl_g->radio_rec_wav_bit_depth_16->setonly();
            break;
        case 24:
            fl_g->radio_rec_wav_bit_depth_24->setonly();
            break;
        case 32:
            fl_g->radio_rec_wav_bit_depth_32->setonly();
            break;
        default:
            fl_g->radio_rec_wav_bit_depth_16->setonly();
            break;
        }
    }

    // Fill MIDI section
    populate_midi_dev_list();
    fl_g->browser_midi_command->clear();
    fl_g->browser_midi_command->add(_("Start/Stop broadcasting"));
    fl_g->browser_midi_command->add(_("Start/Stop recording"));
    fl_g->browser_midi_command->add(_("Master Gain"));
    fl_g->browser_midi_command->add(_("Streaming Gain"));
    fl_g->browser_midi_command->add(_("Recording Gain"));
    fl_g->browser_midi_command->add(_("Primary Device Gain"));
    fl_g->browser_midi_command->add(_("Secondary Device Gain"));
    fl_g->browser_midi_command->add(_("Cross fader"));
    fl_g->browser_midi_command->add(_("Mute/Unmute Primary Device"));
    fl_g->browser_midi_command->add(_("Mute/Unmute Secondary Device"));
    fl_g->browser_midi_command->add(_("Start broadcasting"));
    fl_g->browser_midi_command->add(_("Stop broadcasting"));
    fl_g->browser_midi_command->add(_("Start recording"));
    fl_g->browser_midi_command->add(_("Stop recording"));
    fl_g->browser_midi_command->select(1); // Select first line (Yes, the line counter starts with 1)
    fl_g->check_midi_command_enable->value(cfg.midi.commands[0].enabled);
    fl_g->choice_midi_channel->value(cfg.midi.commands[0].channel);
    fl_g->input_midi_msg_num->value(cfg.midi.commands[0].msg_num);
    fl_g->choice_midi_cc_mode->value(cfg.midi.commands[0].mode);
    fl_g->check_midi_soft_takeover->value(cfg.midi.commands[0].soft_takeover);

    // Disable CC mode and soft takeover for first command (Start/Stop broadcasting)
    fl_g->choice_midi_cc_mode->deactivate();
    fl_g->check_midi_soft_takeover->deactivate();

    if (cfg.rec.filename != NULL && strlen(cfg.rec.filename) > 0) {
        test_file_extension();
    }
    sync_backlog_gui();
    update_aac_gui_state();
    sync_stream_ui_lock();
}

void read_eq_slider_values(void)
{
    cfg.dsp.eq_gain[0] = fl_g->equalizerSlider1->value();
    cfg.dsp.eq_gain[1] = fl_g->equalizerSlider2->value();
    cfg.dsp.eq_gain[2] = fl_g->equalizerSlider3->value();
    cfg.dsp.eq_gain[3] = fl_g->equalizerSlider4->value();
    cfg.dsp.eq_gain[4] = fl_g->equalizerSlider5->value();
    cfg.dsp.eq_gain[5] = fl_g->equalizerSlider6->value();
    cfg.dsp.eq_gain[6] = fl_g->equalizerSlider7->value();
    cfg.dsp.eq_gain[7] = fl_g->equalizerSlider8->value();
    cfg.dsp.eq_gain[8] = fl_g->equalizerSlider9->value();
    cfg.dsp.eq_gain[9] = fl_g->equalizerSlider10->value();
    if (fl_g->equalizerSlider11 != NULL) {
        cfg.dsp.eq_gain[10] = fl_g->equalizerSlider11->value();
        cfg.dsp.eq_gain[11] = fl_g->equalizerSlider12->value();
        if (fl_g->equalizerSlider13 != NULL) {
            cfg.dsp.eq_gain[12] = fl_g->equalizerSlider13->value();
        }
    }
}

void sync_backlog_gui(void)
{
    if (fl_g->equalizerSlider11 == NULL) {
        return;
    }

    // Streaming protocol checkboxes and derived container labels
    update_stream_protocol_widgets();

    // Equalizer 11/12/13
    double g11 = cfg.dsp.eq_gain[10];
    double g12 = cfg.dsp.eq_gain[11];
    char str[16];
    snprintf(str, sizeof(str), "%+.1f", g11);
    fl_g->equalizerGain11->copy_label(str);
    fl_g->equalizerSlider11->value(g11);
    fl_g->equalizerSlider11->value_cb2("dB");
    snprintf(str, sizeof(str), "%+.1f", g12);
    fl_g->equalizerGain12->copy_label(str);
    fl_g->equalizerSlider12->value(g12);
    fl_g->equalizerSlider12->value_cb2("dB");
    if (fl_g->equalizerSlider13 != NULL) {
        double g13 = cfg.dsp.eq_gain[12];
        snprintf(str, sizeof(str), "%+.1f", g13);
        fl_g->equalizerGain13->copy_label(str);
        fl_g->equalizerSlider13->value(g13);
        fl_g->equalizerSlider13->value_cb2("dB");
    }

    // Global lowpass (cutoff in Hz, separate enable checkbox)
    if (fl_g->check_dsp_lowpass_enable != NULL) {
        fl_g->check_dsp_lowpass_enable->value(cfg.dsp.lowpass_active ? 1 : 0);
    }
    if (fl_g->choice_dsp_lowpass != NULL) {
        if (cfg.dsp.lowpass_freq > 0.0f) {
            char lphz[40];
            snprintf(lphz, sizeof(lphz), "%g Hz", floor((double)cfg.dsp.lowpass_freq + 0.5));
            fl_g->choice_dsp_lowpass->value(lphz);
        }
        else {
            fl_g->choice_dsp_lowpass->value("16000 Hz");
        }
        if (cfg.dsp.lowpass_active) {
            fl_g->choice_dsp_lowpass->activate();
            if (fl_g->choice_dsp_lowpass->input()) fl_g->choice_dsp_lowpass->input()->activate();
        }
        else {
            fl_g->choice_dsp_lowpass->deactivate();
            if (fl_g->choice_dsp_lowpass->input()) fl_g->choice_dsp_lowpass->input()->deactivate();
        }
    }

    // Global resampler (codec-aware rate list, free entry, Off shows "Off")
    resampler_ensure_supported(-1, -1, 0);
    rebuild_resampler_choices();

    // FLAC compression
    if (fl_g->slider_stream_flac_compression != NULL) {
        int lvl = cfg.flac_codec_stream.compression;
        if (lvl < 0) {
            lvl = 0;
        }
        if (lvl > 8) {
            lvl = 8;
        }
        fl_g->slider_stream_flac_compression->value(lvl);
        snprintf(str, sizeof(str), "%d", lvl);
        fl_g->text_stream_flac_compression->copy_label(str);

        lvl = cfg.flac_codec_rec.compression;
        if (lvl < 0) {
            lvl = 0;
        }
        if (lvl > 8) {
            lvl = 8;
        }
        fl_g->slider_rec_flac_compression->value(lvl);
        snprintf(str, sizeof(str), "%d", lvl);
        fl_g->text_rec_flac_compression->copy_label(str);
    }

    // Codec specific bitrate fields (Opus, OGG/Vorbis, MP3)
    sync_mp3_channel_widgets(cfg.audio.channel);
    sync_mp3_vbr_quality_widgets();
    if (fl_g->check_stream_mp3_vbr_old != NULL) {
        fl_g->check_stream_mp3_vbr_old->value(cfg.mp3_codec_stream.vbr_old ? 1 : 0);
    }
    if (fl_g->check_rec_mp3_vbr_old != NULL) {
        fl_g->check_rec_mp3_vbr_old->value(cfg.mp3_codec_rec.vbr_old ? 1 : 0);
    }
    sync_container_widgets();
    sync_filter_widgets();
    refresh_codec_bitrate_widgets();

    /* MP3 VBR mode: keep the stored bitrate in sync with the displayed
       quality-table bitrate (stream and recording), also for loaded/shipped
       configs. CBR/ABR keep their explicitly stored target bitrate. */
    {
        int mp3_resync = 0;
        if (!strcmp(cfg.audio.codec, "mp3") && cfg.mp3_codec_stream.bitrate_mode == 1) {
            int idx = mp3_vbr_quality_nearest_index(cfg.mp3_codec_stream.vbr_quality);
            int b = mp3_vbr_quality_bitrate_for_index(cfg.audio.channel, mp3_effective_samplerate(0), idx);
            if (b > 0 && b != cfg.audio.bitrate) {
                cfg.audio.bitrate = b;
                lame_stream.bitrate = b;
                mp3_resync = 1;
            }
        }
        if (!strcmp(cfg.rec.codec, "mp3") && cfg.mp3_codec_rec.bitrate_mode == 1) {
            int idx = mp3_vbr_quality_nearest_index(cfg.mp3_codec_rec.vbr_quality);
            int b = mp3_vbr_quality_bitrate_for_index(cfg.audio.channel, mp3_effective_samplerate(1), idx);
            if (b > 0 && b != cfg.rec.bitrate) {
                cfg.rec.bitrate = b;
                lame_rec.bitrate = b;
                mp3_resync = 1;
            }
        }
        if (mp3_resync) {
            refresh_codec_bitrate_widgets();
        }
    }
    if (cfg.vorbis_codec_stream.bitrate_mode == 1) {
        float q = cfg.vorbis_codec_stream.vbr_quality;
        int kb = 64;
        if (q <= -0.15f) kb = 32;
        else if (q <= -0.05f) kb = 48;
        else if (q < 0.05f) kb = 64;
        else if (q < 0.2f) kb = 80;
        else if (q < 0.35f) kb = 112;
        else if (q < 0.45f) kb = 128;
        else if (q < 0.55f) kb = 160;
        else if (q < 0.65f) kb = 192;
        else if (q < 0.75f) kb = 224;
        else if (q < 0.85f) kb = 256;
        else if (q < 0.95f) kb = 320;
        else kb = 500;
        sync_vorbis_cbr_bitrate_display(0, kb);
    }
    if (cfg.vorbis_codec_rec.bitrate_mode == 1) {
        float q = cfg.vorbis_codec_rec.vbr_quality;
        int kb = 64;
        if (q <= -0.15f) kb = 32;
        else if (q <= -0.05f) kb = 48;
        else if (q < 0.05f) kb = 64;
        else if (q < 0.2f) kb = 80;
        else if (q < 0.35f) kb = 112;
        else if (q < 0.45f) kb = 128;
        else if (q < 0.55f) kb = 160;
        else if (q < 0.65f) kb = 192;
        else if (q < 0.75f) kb = 224;
        else if (q < 0.85f) kb = 256;
        else if (q < 0.95f) kb = 320;
        else kb = 500;
        sync_vorbis_cbr_bitrate_display(1, kb);
    }

    // WAV recording IMA-ADPCM option; PCM bit depth radios are only relevant
    // when ADPCM is off.
    if (fl_g->choice_rec_wav_codec != NULL) {
        int codec = cfg.wav_codec_rec.codec;
        if (codec < 0 || codec > 5) {
            codec = 0;
        }
        fl_g->choice_rec_wav_codec->value(codec);
        fl_g->choice_rec_wav_codec->redraw();
        sync_wav_bitdepth_widgets(1, 0);
    }

    // Experimental WAV streaming bit depth radios
    if (fl_g->choice_stream_wav_codec != NULL) {
        int scodec = cfg.wav_codec_stream.codec;
        if (scodec != 1 && scodec != 3 && scodec != 4 && scodec != 5) {
            scodec = 0;
        }
        int idx = (scodec == 0) ? 0 : (scodec == 1 ? 1 : (scodec == 3 ? 2 : (scodec == 4 ? 3 : 4)));
        fl_g->choice_stream_wav_codec->value(idx);
        fl_g->choice_stream_wav_codec->redraw();
        sync_wav_bitdepth_widgets(0, 0);
    }
}

static Fl_Box *flac_table_cell(int x, int y, int w, int h, const char *text, Fl_Align align,
                               int font_size, Fl_Font font, Fl_Color color)
{
    Fl_Box *cell = new Fl_Box(x, y, w, h, text);
    cell->box(FL_NO_BOX);
    cell->align(align);
    cell->labelsize(font_size);
    cell->labelfont(font);
    cell->labelcolor(color);
    return cell;
}

/* FLAC measurement tables (stream / recording): the table is the one codec
   page element whose cells scale with the available width. */
static Fl_Group *flac_test_tables[2] = { NULL, NULL };
static int flac_test_table_count = 0;
static Fl_My_Double_Window *flac_stream_table_window = NULL;
static Fl_My_Double_Window *flac_rec_table_window = NULL;

static void flac_table_reflow(Fl_Group *table)
{
    if (table == NULL) {
        return;
    }
    Fl_Widget *parent = table->parent();
    if (parent == NULL) {
        return;
    }
    int table_x = 14;
    int table_y = table->y();
    int table_w = parent->w() - 16;
    if (table_w < 394) {
        table_w = 394;
    }
    table->resize(table_x, table_y, table_w, 154);

    /* Base geometry at 394 px width: 6 columns x 10 rows (header + 9 levels). */
    static const int rel_x[6] = { 4, 40, 98, 156, 214, 282 };
    static const int rel_w[6] = { 32, 54, 54, 54, 62, 94 };
    double f = (double)(table_w - 8) / 386.0;
    int n = table->children();
    for (int idx = 0; idx < n; idx++) {
        int row = idx / 6;
        int col = idx % 6;
        int cx = table->x() + (int)lround(rel_x[col] * f);
        int cw = (int)lround(rel_w[col] * f);
        int cy = table->y() + 15 + row * 13;
        table->child(idx)->resize(cx, cy, cw, 13);
    }
    table->redraw();
}

/* Build the measured FLAC compression table into one FLAC codec settings tab.
   Compact layout: the table shares the tab with the shared Filter section. */
static void add_flac_test_table(Fl_Group *tab, int table_y, int hidden)
{
    struct FlacTestRow {
        const char *ratio;
        const char *saved;
        const char *core;
        const char *realtime;
        int note; /* 0 = none, 1 = recommended, 2 = not recommended */
    };
    static const FlacTestRow rows[9] = {
        { "62.60", "37.40", "0.121", "692.3x", 0 },
        { "56.02", "43.98", "0.128", "692.2x", 0 },
        { "55.32", "44.68", "0.148", "603.3x", 0 },
        { "53.47", "46.53", "0.122", "717.3x", 0 },
        { "50.20", "49.80", "0.127", "685.2x", 0 },
        { "49.12", "50.88", "0.153", "579.4x", 1 },
        { "49.04", "50.96", "0.215", "434.9x", 0 },
        { "48.22", "51.78", "0.265", "356.9x", 0 },
        { "48.15", "51.85", "0.390", "246.8x", 2 },
    };
    static const char *level_names[9] = { "0", "1", "2", "3", "4", "5", "6", "7", "8" };
    /* Plain table: no background highlights, no colored text, no bold. */
    const Fl_Color normal_color = FL_FOREGROUND_COLOR;
    const Fl_Align right_in = Fl_Align(FL_ALIGN_RIGHT | FL_ALIGN_INSIDE);
    const Fl_Align left_in = Fl_Align(FL_ALIGN_LEFT | FL_ALIGN_INSIDE);
    Fl_Group *saved_current = Fl_Group::current();

    Fl_Group::current(tab);
    Fl_Group *table = new Fl_Group(14, table_y, 394, 154, gettext("Compression Table"));
    table->box(FL_ENGRAVED_FRAME);
    table->align(Fl_Align(FL_ALIGN_TOP_LEFT));
    table->labelsize(12);
    table->tooltip("Measured with flac 1.5.0 (5 runs per level) on a 5-minute 48 kHz stereo 16-bit test signal. "
                   "Ratio = output/input, Saved = 100 - ratio, 1-core = share of one CPU core, "
                   "x realtime = 300 s / encode time. Level 5 is the default and recommended; level 8 is not recommended.");

    const int hy = table_y + 15;
    const int hh = 13;
    flac_table_cell(18, hy, 32, hh, gettext("Level"), right_in, 11, FL_HELVETICA, normal_color);
    flac_table_cell(54, hy, 54, hh, gettext("Ratio %"), right_in, 11, FL_HELVETICA, normal_color);
    flac_table_cell(112, hy, 54, hh, gettext("Saved %"), right_in, 11, FL_HELVETICA, normal_color);
    flac_table_cell(170, hy, 54, hh, gettext("1-core %"), right_in, 11, FL_HELVETICA, normal_color);
    flac_table_cell(228, hy, 62, hh, gettext("x realtime"), right_in, 11, FL_HELVETICA, normal_color);
    flac_table_cell(296, hy, 94, hh, gettext("Note"), left_in, 11, FL_HELVETICA, normal_color);

    for (int i = 0; i < 9; i++) {
        int y = table_y + 31 + i * 13;
        flac_table_cell(18, y, 32, hh, level_names[i], right_in, 11, FL_HELVETICA, normal_color);
        flac_table_cell(54, y, 54, hh, rows[i].ratio, right_in, 11, FL_HELVETICA, normal_color);
        flac_table_cell(112, y, 54, hh, rows[i].saved, right_in, 11, FL_HELVETICA, normal_color);
        flac_table_cell(170, y, 54, hh, rows[i].core, right_in, 11, FL_HELVETICA, normal_color);
        flac_table_cell(228, y, 62, hh, rows[i].realtime, right_in, 11, FL_HELVETICA, normal_color);
        if (rows[i].note == 1) {
            flac_table_cell(296, y, 94, hh, gettext("recommended"), left_in, 11, FL_HELVETICA, normal_color);
        }
        else if (rows[i].note == 2) {
            flac_table_cell(296, y, 94, hh, gettext("not recommended"), left_in, 11, FL_HELVETICA, normal_color);
        }
        else {
            flac_table_cell(296, y, 94, hh, "", left_in, 11, FL_HELVETICA, normal_color);
        }
    }

    table->end();
    if (flac_test_table_count < 2) {
        flac_test_tables[flac_test_table_count++] = table;
    }
    flac_table_reflow(table);
    Fl_Group::current(saved_current);
    tab->init_sizes();
    if (hidden) {
        table->hide();
    }
}

static int flac_table_visible[2] = { 0, 0 };
void flac_table_toggle(int rec)
{
    if (rec < 0 || rec > 1) {
        return;
    }
    Fl_My_Double_Window *win = (rec == 0) ? flac_stream_table_window : flac_rec_table_window;
    if (win == NULL) {
        return;
    }
    int show = win->shown() ? 0 : 1;
    flac_table_visible[rec] = show;
    if (show) {
        Fl_Window *owner = NULL;
        if (fl_g != NULL) {
            owner = (rec == 0) ? fl_g->window_stream_codec_settings : fl_g->window_rec_codec_settings;
        }
        if (owner != NULL) {
            win->position(owner->x() + 4, owner->y() + 90);
        }
        if (flac_test_tables[rec] != NULL) {
            flac_table_reflow(flac_test_tables[rec]);
        }
        win->show();
    }
    else {
        win->hide();
    }
    Fl_Button *info = (fl_g == NULL) ? NULL : (rec == 0 ? fl_g->flac_info_stream : fl_g->flac_info_rec);
    if (info != NULL) {
        info->redraw();
    }
}

int flac_table_is_visible(int rec)
{
    if (rec < 0 || rec > 1) {
        return 0;
    }
    return flac_table_visible[rec];
}

static void backlog_check_mp3_vbr_old_cb(Fl_Widget *, void *)
{
    check_stream_mp3_vbr_old_cb();
}

static void backlog_check_rec_mp3_vbr_old_cb(Fl_Widget *, void *)
{
    check_rec_mp3_vbr_old_cb();
}

static void backlog_radio_wav_u8_cb(Fl_Widget *, void *)
{
    radio_rec_wav_bit_depth_u8_cb();
}

static void backlog_radio_wav_f32_cb(Fl_Widget *, void *)
{
    radio_rec_wav_bit_depth_f32_cb();
}

static void backlog_radio_stream_wav_set(int bit_depth, int float32)
{
    cfg.wav_codec_stream.bit_depth = bit_depth;
    cfg.wav_codec_stream.float32 = float32 ? 1 : 0;
    update_wav_streaming_gui();
}

static void backlog_radio_stream_wav_u8_cb(Fl_Widget *, void *)
{
    backlog_radio_stream_wav_set(8, 0);
}

static void backlog_radio_stream_wav_16_cb(Fl_Widget *, void *)
{
    backlog_radio_stream_wav_set(16, 0);
}

static void backlog_radio_stream_wav_24_cb(Fl_Widget *, void *)
{
    backlog_radio_stream_wav_set(24, 0);
}

static void backlog_radio_stream_wav_32_cb(Fl_Widget *, void *)
{
    backlog_radio_stream_wav_set(32, 0);
}

static void backlog_radio_stream_wav_f32_cb(Fl_Widget *, void *)
{
    backlog_radio_stream_wav_set(32, 1);
}

static void backlog_check_rec_wav_adpcm_cb(Fl_Widget *, void *)
{
    check_rec_wav_adpcm_cb();
}

static void backlog_choice_rec_wav_codec_cb(Fl_Widget *, void *)
{
    choice_rec_wav_codec_cb();
}

static void backlog_choice_stream_wav_codec_cb(Fl_Widget *, void *)
{
    choice_stream_wav_codec_cb();
}

static void backlog_choice_stream_wav_endianness_cb(Fl_Widget *, void *)
{
    choice_stream_wav_endianness_cb();
}

static void backlog_choice(Fl_Choice *w, int x, int y, int ww, int hh, const char *label)
{
    if (w == NULL) return;
    w->resize(x, y, ww, hh);
    w->labelsize(12);
    w->textsize(12);
    if (label != NULL) w->copy_label(gettext(label));
    w->align(Fl_Align(FL_ALIGN_TOP_LEFT));
}

static void backlog_ichoice(Fl_Input_Choice *w, int x, int y, int ww, int hh, const char *label, int ls = 12, int ts = 12)
{
    if (w == NULL) return;
    w->resize(x, y, ww, hh);
    w->labelsize(ls);
    w->textsize(ts);
    if (w->input() != NULL) {
        w->input()->when(FL_WHEN_ENTER_KEY | FL_WHEN_RELEASE);
    }
    if (label != NULL) w->copy_label(gettext(label));
    w->align(Fl_Align(FL_ALIGN_TOP_LEFT));
}

static void backlog_value_input(Fl_Value_Input *w, int x, int y, int ww, int hh, int fs)
{
    if (w == NULL) return;
    w->resize(x, y, ww, hh);
    w->labelsize(fs);
    w->textsize(fs);
    w->align(Fl_Align(FL_ALIGN_TOP_LEFT));
}

static void backlog_check(Fl_Check_Button *w, int x, int y, int ww, int hh, int fs)
{
    if (w == NULL) return;
    w->resize(x, y, ww, hh);
    w->labelsize(fs);
}

static void backlog_layout_mp3(int rec)
{
    Fl_Choice *enc = rec ? fl_g->choice_rec_mp3_enc_quality : fl_g->choice_stream_mp3_enc_quality;
    Fl_Choice *stereo = rec ? fl_g->choice_rec_mp3_stereo_mode : fl_g->choice_stream_mp3_stereo_mode;
    Fl_Choice *bmode = rec ? fl_g->choice_rec_mp3_bitrate_mode : fl_g->choice_stream_mp3_bitrate_mode;
    Fl_Choice *resamp = rec ? fl_g->choice_rec_mp3_resampling_freq : fl_g->choice_stream_mp3_resampling_freq;
    Fl_Input_Choice *vbrq = rec ? fl_g->choice_rec_mp3_vbr_quality : fl_g->choice_stream_mp3_vbr_quality;
    Fl_Input_Choice *vbrmin = rec ? fl_g->choice_rec_mp3_vbr_min_bitrate : fl_g->choice_stream_mp3_vbr_min_bitrate;
    Fl_Input_Choice *vbrmax = rec ? fl_g->choice_rec_mp3_vbr_max_bitrate : fl_g->choice_stream_mp3_vbr_max_bitrate;
    Fl_Check_Button *force = rec ? fl_g->check_rec_mp3_force_min_bitrate : fl_g->check_stream_mp3_force_min_bitrate;
    Fl_Check_Button *vbr_old = rec ? fl_g->check_rec_mp3_vbr_old : fl_g->check_stream_mp3_vbr_old;
    Fl_Input_Choice *cbr = rec ? fl_g->choice_rec_mp3_bitrate : fl_g->choice_stream_mp3_bitrate;
    Fl_Value_Input *lp_f = rec ? fl_g->input_rec_mp3_lowpass_freq : fl_g->input_stream_mp3_lowpass_freq;
    Fl_Value_Input *lp_w = rec ? fl_g->input_rec_mp3_lowpass_width : fl_g->input_stream_mp3_lowpass_width;
    Fl_Value_Input *hp_f = rec ? fl_g->input_rec_mp3_highpass_freq : fl_g->input_stream_mp3_highpass_freq;
    Fl_Value_Input *hp_w = rec ? fl_g->input_rec_mp3_highpass_width : fl_g->input_stream_mp3_highpass_width;
    Fl_Check_Button *lp_cf = rec ? fl_g->check_rec_mp3_activate_lowpass_freq : fl_g->check_stream_mp3_activate_lowpass_freq;
    Fl_Check_Button *lp_cw = rec ? fl_g->check_rec_mp3_activate_lowpass_width : fl_g->check_stream_mp3_activate_lowpass_width;
    Fl_Check_Button *hp_cf = rec ? fl_g->check_rec_mp3_activate_highpass_freq : fl_g->check_stream_mp3_activate_highpass_freq;
    Fl_Check_Button *hp_cw = rec ? fl_g->check_rec_mp3_activate_highpass_width : fl_g->check_stream_mp3_activate_highpass_width;
    Fl_Group *vbr_group = (Fl_Group *)vbrq->parent();
    Fl_Group *lp_group = (Fl_Group *)lp_f->parent();
    Fl_Group *hp_group = (Fl_Group *)hp_f->parent();

    /* Row 1: bitrate mode, CBR/ABR bitrate, encoding quality. Left column
       continues with the MP3-internal lowpass box and the resampler. */
    backlog_choice(bmode, 20, 46, 104, 22, "Bitrate Mode");
    backlog_choice(enc, 252, 46, 154, 22, "Encoding Quality");
    lp_group->resize(16, 96, 104, 118);
    lp_group->labelsize(12);
    lp_group->copy_label("Lowpass (kHz)");
    backlog_check(lp_cf, 20, 128, 18, 18, 12);
    backlog_value_input(lp_f, 40, 125, 72, 24, 12);
    lp_f->copy_label("Frequency");
    backlog_check(lp_cw, 20, 168, 18, 18, 12);
    backlog_value_input(lp_w, 40, 165, 72, 24, 12);
    lp_w->copy_label("Width");
    lp_group->init_sizes();
    backlog_choice(resamp, 16, 236, 104, 22, "Resampling");

    /* Middle column: CBR/ABR bitrate, MP3-internal highpass box, channel mode */
    backlog_ichoice(cbr, 134, 46, 110, 22, "Bitrate (CBR/ABR)", 12, 12);
    hp_group->resize(134, 96, 104, 118);
    hp_group->labelsize(12);
    hp_group->copy_label("Highpass (kHz)");
    backlog_check(hp_cf, 138, 128, 18, 18, 12);
    backlog_value_input(hp_f, 158, 125, 72, 24, 12);
    hp_f->copy_label("Frequency");
    backlog_check(hp_cw, 138, 168, 18, 18, 12);
    backlog_value_input(hp_w, 158, 165, 72, 24, 12);
    hp_w->copy_label("Width");
    hp_group->init_sizes();
    backlog_choice(stereo, 134, 236, 110, 22, "Channel Mode");

    /* Right column: encoding quality on top, VBR/ABR block underneath.
       The block starts one row lower so its frame aligns with the
       lowpass/highpass boxes on the left and in the middle. */
    vbr_group->resize(252, 96, 154, 194);
    vbr_group->labelsize(12);
    vbr_group->copy_label("VBR/ABR");
    backlog_ichoice(vbrq, 258, 128, 142, 24, "VBR-Quality", 12, 12);
    backlog_ichoice(vbrmin, 258, 180, 142, 24, "Min. Bitrate", 12, 12);
    backlog_check(force, 255, 214, 70, 18, 12);
    backlog_check(vbr_old, 327, 214, 62, 18, 12);
    backlog_ichoice(vbrmax, 258, 248, 142, 24, "Max. Bitrate", 12, 12);
    vbr_group->init_sizes();
}

static void backlog_layout_vorbis(int rec)
{
    Fl_Choice *mode = rec ? fl_g->choice_rec_vorbis_bitrate_mode : fl_g->choice_stream_vorbis_bitrate_mode;
    Fl_Input_Choice *br = rec ? fl_g->choice_rec_ogg_bitrate : fl_g->choice_stream_ogg_bitrate;
    Fl_Input_Choice *q = rec ? fl_g->choice_rec_vorbis_vbr_quality : fl_g->choice_stream_vorbis_vbr_quality;
    Fl_Choice *mn = rec ? fl_g->choice_rec_vorbis_vbr_min_bitrate : fl_g->choice_stream_vorbis_vbr_min_bitrate;
    Fl_Choice *mx = rec ? fl_g->choice_rec_vorbis_vbr_max_bitrate : fl_g->choice_stream_vorbis_vbr_max_bitrate;
    Fl_Group *tab = rec ? fl_g->tab_rec_ogg : fl_g->tab_stream_ogg;
    static Fl_Group *vbr_groups[2] = { NULL, NULL };

    backlog_choice(mode, 20, 46, 180, 22, "Bitrate Mode");
    backlog_ichoice(br, 20, 106, 180, 22, "Bitrate");

    /* VBR quality / min / max bundled into one engraved box like MP3's
       VBR/ABR block. The three widgets are reparented from the tab. */
    Fl_Group *vbr = vbr_groups[rec];
    if (vbr == NULL) {
        Fl_Group *saved = Fl_Group::current();
        Fl_Group::current(tab);
        vbr = new Fl_Group(222, 46, 182, 168, gettext("VBR/ABR"));
        vbr->box(FL_ENGRAVED_FRAME);
        vbr->align(Fl_Align(FL_ALIGN_TOP_LEFT));
        vbr->labelsize(12);
        if (q != NULL && q->parent() != NULL) {
            q->parent()->remove(q);
        }
        if (mn != NULL && mn->parent() != NULL) {
            mn->parent()->remove(mn);
        }
        if (mx != NULL && mx->parent() != NULL) {
            mx->parent()->remove(mx);
        }
        if (q != NULL) vbr->add(q);
        if (mn != NULL) vbr->add(mn);
        if (mx != NULL) vbr->add(mx);
        Fl_Group::current(saved);
        vbr_groups[rec] = vbr;
    }
    backlog_ichoice(q, 230, 78, 166, 26, "VBR Quality (Bitrate)");
    if (q != NULL) {
        q->tooltip("Freieingabe der Qualitaet (0.000 - 1.000, bei aoTuV auch negativ)\n"
                   "Notizen: 448k bei Q9.71, 384k bei Q9.355, 40k bei Q-1.5");
    }
    backlog_choice(mn, 230, 128, 166, 24, "VBR min. Bitrate");
    backlog_choice(mx, 230, 174, 166, 24, "VBR max. Bitrate");
    vbr->init_sizes();
    tab->init_sizes();
}

static void backlog_layout_opus(int rec)
{
    Fl_Choice *mode = rec ? fl_g->choice_rec_opus_bitrate_mode : fl_g->choice_stream_opus_bitrate_mode;
    Fl_Input_Choice *br = rec ? fl_g->choice_rec_opus_bitrate : fl_g->choice_stream_opus_bitrate;
    Fl_Choice *q = rec ? fl_g->choice_rec_opus_quality : fl_g->choice_stream_opus_quality;
    Fl_Choice *type = rec ? fl_g->choice_rec_opus_audio_type : fl_g->choice_stream_opus_audio_type;
    Fl_Choice *bw = rec ? fl_g->choice_rec_opus_bandwidth : fl_g->choice_stream_opus_bandwidth;

    backlog_choice(q, 20, 46, 180, 22, "Encoding Complexity");
    backlog_choice(bw, 222, 46, 182, 22, "Max. Bandwidth");
    backlog_choice(mode, 20, 106, 180, 22, "Bitrate Mode");
    backlog_ichoice(br, 222, 106, 182, 22, "Bitrate (CBR/VBR)");
    backlog_choice(type, 20, 166, 180, 22, "Optimize for");
}

static void backlog_layout_aac(int rec)
{
    Fl_Choice *profile = rec ? fl_g->choice_rec_aac_profile : fl_g->choice_stream_aac_profile;
    Fl_Choice *mode = rec ? fl_g->choice_rec_aac_bitrate_mode : fl_g->choice_stream_aac_bitrate_mode;
    Fl_Input_Choice *cbr = rec ? fl_g->choice_rec_aac_bitrate : fl_g->choice_stream_aac_bitrate;
    Fl_Choice *after = rec ? fl_g->choice_rec_aac_afterburner : fl_g->choice_stream_aac_afterburner;
    Fl_Choice *vbr = rec ? fl_g->choice_rec_aac_vbr_level : fl_g->choice_stream_aac_vbr_level;

    backlog_choice(profile, 20, 46, 180, 22, "Profile");
    backlog_choice(after, 222, 46, 182, 22, "Afterburner");
    backlog_choice(mode, 20, 92, 180, 22, "Bitrate Mode");
    backlog_ichoice(cbr, 20, 138, 180, 24, "CBR Bitrate");
    backlog_choice(vbr, 222, 138, 182, 24, "VBR Level");

    if (rec) {
        backlog_check(fl_g->check_rec_aac_mp4, 20, 186, 360, 18, 12);
    }
    /* The streaming AAC protocol checkboxes are reparented into the shared
       "Streaming protocols" box when it is created below. */
}

static void backlog_layout_wav(void)
{
    /* Bit depth box: compact two-row layout, 4/8/16 on top and 24/32/32 bit (float) below. */
    Fl_Group *grp = (Fl_Group *)fl_g->radio_rec_wav_bit_depth_16->parent();
    if (grp != NULL) {
        grp->resize(14, 48, 394, 66);
        grp->labelsize(12);
        grp->align(Fl_Align(FL_ALIGN_TOP_LEFT));
        grp->copy_label(gettext("Bit depth"));
    }
    struct WavDepthPos { Fl_Round_Button *r; int x; int y; int w; const char *label; };
    WavDepthPos rec_pos[6] = {
        { fl_g->radio_rec_wav_bit_depth_4,   34, 57, 100, "4 bit" },
        { fl_g->radio_rec_wav_bit_depth_u8, 164, 57, 100, "8 bit" },
        { fl_g->radio_rec_wav_bit_depth_16, 294, 57, 100, "16 bit" },
        { fl_g->radio_rec_wav_bit_depth_24,  34, 81, 100, "24 bit" },
        { fl_g->radio_rec_wav_bit_depth_32, 164, 81, 100, "32 bit" },
        { fl_g->radio_rec_wav_bit_depth_f32, 292, 81, 116, "32 bit (float)" },
    };
    for (int i = 0; i < 6; i++) {
        Fl_Round_Button *r = rec_pos[i].r;
        if (r == NULL) continue;
        r->resize(rec_pos[i].x, rec_pos[i].y, rec_pos[i].w, 24);
        r->labelsize(14);
        r->copy_label(gettext(rec_pos[i].label));
    }
    if (grp != NULL) grp->init_sizes();

    Fl_Group *sgrp = (fl_g->radio_stream_wav_bit_depth_16 != NULL)
                     ? (Fl_Group *)fl_g->radio_stream_wav_bit_depth_16->parent() : NULL;
    if (sgrp != NULL) {
        sgrp->resize(14, 76, 394, 66);
        sgrp->labelsize(12);
        sgrp->align(Fl_Align(FL_ALIGN_TOP_LEFT));
        sgrp->copy_label(gettext("Bit depth"));
    }
    WavDepthPos stream_pos[6] = {
        { fl_g->radio_stream_wav_bit_depth_4,   34, 85, 100, "4 bit" },
        { fl_g->radio_stream_wav_bit_depth_u8, 164, 85, 100, "8 bit" },
        { fl_g->radio_stream_wav_bit_depth_16, 294, 85, 100, "16 bit" },
        { fl_g->radio_stream_wav_bit_depth_24,  34, 109, 100, "24 bit" },
        { fl_g->radio_stream_wav_bit_depth_32, 164, 109, 100, "32 bit" },
        { fl_g->radio_stream_wav_bit_depth_f32, 292, 109, 116, "32 bit (float)" },
    };
    for (int i = 0; i < 6; i++) {
        Fl_Round_Button *r = stream_pos[i].r;
        if (r == NULL) continue;
        r->resize(stream_pos[i].x, stream_pos[i].y, stream_pos[i].w, 24);
        r->labelsize(14);
        r->copy_label(gettext(stream_pos[i].label));
    }
    if (sgrp != NULL) sgrp->init_sizes();
}

static void backlog_layout_flac(int rec)
{
    Fl_Round_Button *r16 = rec ? fl_g->radio_rec_flac_bit_depth_16 : fl_g->radio_stream_flac_bit_depth_16;
    Fl_Round_Button *r24 = rec ? fl_g->radio_rec_flac_bit_depth_24 : fl_g->radio_stream_flac_bit_depth_24;
    Fl_Group *bd = (Fl_Group *)r16->parent();
    Fl_Value_Slider *sl = rec ? fl_g->slider_rec_flac_compression : fl_g->slider_stream_flac_compression;
    Fl_Text_Display *tx = rec ? fl_g->text_rec_flac_compression : fl_g->text_stream_flac_compression;
    Fl_Group *comp = (Fl_Group *)sl->parent();

    if (bd != NULL) {
        bd->resize(14, 46, 394, 54);
        bd->labelsize(12);
        bd->align(Fl_Align(FL_ALIGN_TOP_LEFT));
        bd->copy_label(gettext("Bit depth"));
    }
    if (r16) { r16->resize(104, 62, 84, 24); r16->labelsize(12); }
    if (r24) { r24->resize(248, 62, 90, 24); r24->labelsize(12); }
    if (bd != NULL) bd->init_sizes();

    if (comp != NULL) {
        comp->resize(14, 126, 394, 58);
        comp->labelsize(12);
        comp->copy_label(gettext("Compression level (0-8)"));
        comp->align(Fl_Align(FL_ALIGN_TOP_LEFT));
    }
    /* The slider already displays its numeric value; the old readout duplicated it. */
    if (tx) { tx->resize(54, 144, 30, 28); tx->labelsize(12); tx->hide(); }
    if (sl) { sl->resize(54, 144, 334, 28); sl->labelsize(12); }
    if (comp != NULL) comp->init_sizes();
}

/* Lowpass uses a checkbox plus a free Hz input. The dropdown offers common
   cutoff presets while the text field keeps accepting any typed Hz value
   (e.g. 16000 or 16k); the value is clamped to 20 Hz .. 0.45 x samplerate. */
static void backlog_add_lowpass_items(Fl_Input_Choice *ch)
{
    static const char *presets[] = {
        "4000 Hz", "6000 Hz", "8000 Hz", "10000 Hz", "11000 Hz", "12000 Hz", "13000 Hz", "14000 Hz",
        "15000 Hz", "16000 Hz", "17000 Hz", "18000 Hz", "20000 Hz", "22000 Hz"
    };
    if (ch == NULL) {
        return;
    }
    ch->clear();
    for (size_t i = 0; i < sizeof(presets) / sizeof(presets[0]); i++) {
        ch->add(presets[i]);
    }
}

static Fl_Box *backlog_filter_label(int x, int y, int w, const char *text)
{
    Fl_Box *lbl = new Fl_Box(x, y, w, 24, gettext(text));
    lbl->box(FL_NO_BOX);
    lbl->align(Fl_Align(FL_ALIGN_LEFT | FL_ALIGN_INSIDE));
    lbl->labelsize(12);
    lbl->labelcolor(FL_FOREGROUND_COLOR);
    return lbl;
}

static int backlog_text_width(const char *s)
{
    int w = 0, h = 0;
    fl_font(FL_HELVETICA, 12);
    fl_measure(s, w, h, 0);
    return w;
}

static int backlog_inline_x(Fl_Check_Button *row, const char *inline_label, int control_w)
{
    int lw = row != NULL && row->label() != NULL ? backlog_text_width(row->label()) : 0;
    int x = 24 + 15 + lw + 10;
    int max_x = 400 - control_w;
    if (x > max_x) x = max_x;
    return x;
}

/* Thin right curly brace drawn with 1 px lines (grouping HLS/DASH rows). */
class Fl_Thin_Brace : public Fl_Widget {
public:
    Fl_Thin_Brace(int x, int y, int w, int h) : Fl_Widget(x, y, w, h) { box(FL_NO_BOX); }
    void draw() override {
        fl_color(labelcolor());
        fl_line_style(FL_SOLID, 1);
        const int X = x(), Y = y(), W = w(), H = h();
        const int tip = W - 1, mid = H / 2;
        /* Thin right curly brace: top/bottom curls, straight stems and the
           middle tip pointing right to the HLS/DASH container choice. */
        static const int pts[][2] = {
            {0, 0}, {4, 1}, {5, 4}, {5, 8},
            {5, mid - 8}, {5, mid - 4}, {6, mid - 1}, {tip, mid},
            {6, mid + 1}, {5, mid + 4}, {5, mid + 8},
            {5, H - 8}, {5, H - 4}, {4, H - 1}, {0, H}
        };
        for (size_t i = 1; i < sizeof(pts) / sizeof(pts[0]); i++) {
            fl_line(X + pts[i - 1][0], Y + pts[i - 1][1], X + pts[i][0], Y + pts[i][1]);
        }
        fl_line_style(0);
    }
};

static Fl_Group *backlog_protocol_group(Fl_Group *tab, int rows, int top)
{
    int h = 16 + rows * 22 + 8;
    Fl_Group::current(tab);
    Fl_Group *g = new Fl_Group(14, top, 394, h, gettext("Streaming protocols"));
    g->box(FL_ENGRAVED_FRAME);
    g->align(Fl_Align(FL_ALIGN_TOP_LEFT));
    g->labelsize(12);
    return g;
}

static Fl_Check_Button *backlog_protocol_check(int y, const char *label, const char *tip, Fl_Callback *cb)
{
    Fl_Check_Button *c = new Fl_Check_Button(24, y, 374, 20, gettext(label));
    (void)tip;
    c->down_box(FL_DOWN_BOX);
    c->labelsize(12);
    c->callback(cb);
    return c;
}

static void backlog_add_filter_section(Fl_Group *tab, CodecFilterWidgets &f)
{
    Fl_Group *saved_current = Fl_Group::current();
    Fl_Group::current(tab);

    Fl_Group *g = new Fl_Group(14, 422, 394, 134, gettext("Filter"));
    g->box(FL_ENGRAVED_FRAME);
    g->align(Fl_Align(FL_ALIGN_TOP_LEFT));
    g->labelsize(12);

    /* Row 1: [ ] Lowpass [16000 Hz] - checkbox and free Hz input on one row */
    f.check_lowpass = new Fl_Check_Button(22, 438, 126, 24, gettext("Lowpass"));
    f.check_lowpass->down_box(FL_DOWN_BOX);
    f.check_lowpass->labelsize(12);
    f.check_lowpass->tooltip("Shared lowpass filter cutoff (applies to stream and recording)");
    f.check_lowpass->callback((Fl_Callback *)filter_check_lowpass_cb);

    f.choice_lowpass = new Fl_Input_Choice(156, 438, 236, 24);
    f.choice_lowpass->down_box(FL_BORDER_BOX);
    f.choice_lowpass->labelsize(12);
    f.choice_lowpass->textsize(14);
    f.choice_lowpass->tooltip("Lowpass cutoff (free entry, e.g. 16000 or 16k); value shown in Hz, clamped to 20 Hz .. 0.45 x samplerate");
    f.choice_lowpass->input()->when(FL_WHEN_ENTER_KEY | FL_WHEN_RELEASE);
    backlog_add_lowpass_items(f.choice_lowpass);
    f.choice_lowpass->value("16000 Hz");
    f.choice_lowpass->callback((Fl_Callback *)filter_choice_lowpass_cb);

    /* Row 2: [ ] Resampler [rate] */
    f.check_resampler = new Fl_Check_Button(22, 464, 126, 24, gettext("Resampler"));
    f.check_resampler->down_box(FL_DOWN_BOX);
    f.check_resampler->labelsize(12);
    f.check_resampler->tooltip("Direction-specific output resampler (streaming or recording)");
    f.check_resampler->callback((Fl_Callback *)filter_check_resampler_cb);

    f.choice_resampler = new Fl_Input_Choice(156, 464, 236, 24);
    f.choice_resampler->down_box(FL_BORDER_BOX);
    f.choice_resampler->labelsize(12);
    f.choice_resampler->textsize(14);
    f.choice_resampler->tooltip("Output resampler rate for this direction (pick a rate or type any supported Hz value)");
    f.choice_resampler->input()->when(FL_WHEN_ENTER_KEY | FL_WHEN_RELEASE);
    f.choice_resampler->callback((Fl_Callback *)filter_choice_resampler_cb);

    /* Row 3: Channel mode label + selection box (same width/alignment) */
    backlog_filter_label(22, 490, 126, "Channel mode");

    f.choice_channel = new Fl_Choice(156, 490, 236, 24);
    f.choice_channel->down_box(FL_BORDER_BOX);
    f.choice_channel->labelsize(12);
    f.choice_channel->textsize(14);
    f.choice_channel->tooltip("Global channel mode (Mono / Stereo), shared with the Audio settings");
    f.choice_channel->add(gettext("Mono"));
    f.choice_channel->add(gettext("Stereo"));
    f.choice_channel->callback((Fl_Callback *)filter_choice_channel_cb);

    g->end();
    f.group = g;
    Fl_Group::current(saved_current);
    tab->init_sizes();
}

static void backlog_codec_window_resize_cb(Fl_Widget *w, void *data)
{
    Fl_Window *win = (Fl_Window *)w;
    Fl_Widget *tabs = (Fl_Widget *)data;

    for (int i = 0; i < win->children(); i++) {
        Fl_Widget *c = win->child(i);
        if (c == tabs) {
            continue;
        }
        c->resize((win->w() - c->w()) / 2, win->h() - 30, c->w(), c->h());
    }
    for (int i = 0; i < flac_test_table_count; i++) {
        flac_table_reflow(flac_test_tables[i]);
    }
}

static void backlog_choice_rec_vorbis_ogg_ext_cb(Fl_Widget *, void *)
{
    choice_rec_vorbis_ogg_ext_cb();
}

static int *rec_container_field(int idx)
{
    switch (idx) {
    case 0: return &cfg.mp3_codec_rec.container;
    case 1: return &cfg.aac_codec_rec.container;
    case 2: return &cfg.opus_codec_rec.container;
    case 3: return &cfg.vorbis_codec_rec.container;
    case 4: return &cfg.flac_codec_rec.container;
    case 5: return &cfg.wav_codec_rec.container;
    default: return NULL;
    }
}

int rec_wav_fmp4_supported(void)
{
    if (cfg.wav_codec_rec.codec != 0) {
        return 0;
    }
    if (cfg.wav_codec_rec.float32) {
        return 1;
    }
    return (cfg.wav_codec_rec.bit_depth == 16 ||
            cfg.wav_codec_rec.bit_depth == 24 ||
            cfg.wav_codec_rec.bit_depth == 32) ? 1 : 0;
}

void sync_wav_bitdepth_widgets(int is_rec, int reset_pcm)
{
    if (fl_g == NULL) {
        return;
    }
    int codec = is_rec ? cfg.wav_codec_rec.codec : cfg.wav_codec_stream.codec;
    Fl_Round_Button *r8 = is_rec ? fl_g->radio_rec_wav_bit_depth_u8 : fl_g->radio_stream_wav_bit_depth_u8;
    Fl_Round_Button *r16 = is_rec ? fl_g->radio_rec_wav_bit_depth_16 : fl_g->radio_stream_wav_bit_depth_16;
    Fl_Round_Button *r24 = is_rec ? fl_g->radio_rec_wav_bit_depth_24 : fl_g->radio_stream_wav_bit_depth_24;
    Fl_Round_Button *r32 = is_rec ? fl_g->radio_rec_wav_bit_depth_32 : fl_g->radio_stream_wav_bit_depth_32;
    Fl_Round_Button *rf = is_rec ? fl_g->radio_rec_wav_bit_depth_f32 : fl_g->radio_stream_wav_bit_depth_f32;
    Fl_Round_Button *r4 = is_rec ? fl_g->radio_rec_wav_bit_depth_4 : fl_g->radio_stream_wav_bit_depth_4;
    Fl_Round_Button *pcm_radios[5] = { r8, r16, r24, r32, rf };

    if (codec == 0 && reset_pcm) {
        if (is_rec) {
            cfg.wav_codec_rec.bit_depth = 16;
            cfg.wav_codec_rec.float32 = 0;
        }
        else {
            cfg.wav_codec_stream.bit_depth = 16;
            cfg.wav_codec_stream.float32 = 0;
        }
    }
    for (int i = 0; i < 5; i++) {
        if (pcm_radios[i] != NULL) pcm_radios[i]->value(0);
    }
    if (r4 != NULL) r4->value(0);

    if (codec == 0) {
        for (int i = 0; i < 5; i++) {
            if (pcm_radios[i] != NULL) pcm_radios[i]->activate();
        }
        if (r4 != NULL) r4->deactivate();
        int bd = is_rec ? cfg.wav_codec_rec.bit_depth : cfg.wav_codec_stream.bit_depth;
        int f32 = is_rec ? cfg.wav_codec_rec.float32 : cfg.wav_codec_stream.float32;
        Fl_Round_Button *sel = r16;
        if (f32) sel = rf;
        else if (bd == 8) sel = r8;
        else if (bd == 24) sel = r24;
        else if (bd == 32) sel = r32;
        if (sel != NULL) sel->value(1);
    }
    else {
        for (int i = 0; i < 5; i++) {
            if (pcm_radios[i] != NULL) pcm_radios[i]->deactivate();
        }
        if (r4 != NULL) r4->deactivate();
        if (codec == 1 || codec == 2) {
            if (r4 != NULL) r4->value(1);
        }
        else if (codec == 3 || codec == 4) {
            if (r8 != NULL) r8->value(1);
        }
        else if (codec == 5) {
            if (r16 != NULL) r16->value(1);
        }
    }
    for (int i = 0; i < 5; i++) {
        if (pcm_radios[i] != NULL) pcm_radios[i]->redraw();
    }
    if (r4 != NULL) r4->redraw();

    if (is_rec) {
        int fmp4_ok = rec_wav_fmp4_supported();
        if (!fmp4_ok && cfg.wav_codec_rec.container == 1) {
            cfg.wav_codec_rec.container = 0;
        }
        Fl_Round_Button *fmp4 = fl_g->container_radio_rec[5][1];
        if (fmp4 != NULL) {
            if (fmp4_ok) fmp4->activate();
            else fmp4->deactivate();
            fmp4->redraw();
        }
    }
}

void sync_container_widgets(void)
{
    if (fl_g == NULL) {
        return;
    }
    for (int idx = 0; idx < 6; idx++) {
        int *field = rec_container_field(idx);
        int val = field ? *field : 0;
        if (idx == 1) {
            val = cfg.aac_codec_rec.container;
        }
        if (idx == 5 && val == 1 && !rec_wav_fmp4_supported()) {
            cfg.wav_codec_rec.container = 0;
            val = 0;
        }
        int rows = fl_g->container_rows_rec[idx];
        if (rows < 1) continue;
        if (val < 0) val = 0;
        if (val >= rows) val = rows - 1;
        for (int j = 0; j < rows; j++) {
            Fl_Round_Button *r = fl_g->container_radio_rec[idx][j];
            if (r != NULL) {
                if (idx == 5 && j == 1) {
                    if (rec_wav_fmp4_supported()) r->activate();
                    else r->deactivate();
                }
                /* setonly() keeps the checked radio visible even while the
                   whole recording page is disabled (greyed out). */
                if (j == val) r->setonly();
                else r->value(0);
                r->redraw();
            }
        }
    }
    if (fl_g->choice_rec_vorbis_ogg_ext != NULL) {
        fl_g->choice_rec_vorbis_ogg_ext->value(cfg.vorbis_codec_rec.ogg_ext ? 1 : 0);
        fl_g->choice_rec_vorbis_ogg_ext->redraw();
    }
    if (fl_g->check_rec_aac_mp4 != NULL) {
        fl_g->check_rec_aac_mp4->value(cfg.aac_codec_rec.container == 1 ? 1 : 0);
    }
}

/* Recording codec pages: selectable container box with round radio buttons.
   Options are mutually exclusive; changing one updates the cfg, file
   extension and the affected muxer/encoder container. */
static void backlog_add_rec_container_box(Fl_Group *tab, int idx, int vorbis_ext_choice)
{
    static const char *labels[6][4] = {
        { gettext_noop("MPEG Audio ES (.mp3)"), gettext_noop("RIFF WAV (.wav)"), gettext_noop("fMP4 (.m4a)"), gettext_noop("MKV (.mka)") },
        { gettext_noop("Raw ADTS/LOAS (.aac/.loas)"), gettext_noop("fMP4 (.m4a)"), gettext_noop("MKV (.mka)"), NULL },
        { gettext_noop("Ogg (.opus)"), gettext_noop("fMP4 (.m4a)"), gettext_noop("WebM (.webm)"), gettext_noop("MKV (.mka)") },
        { gettext_noop("Ogg Vorbis"), gettext_noop("WebM (.webm)"), gettext_noop("MKV (.mka)"), NULL },
        { gettext_noop("FLAC (.flac)"), gettext_noop("fMP4 (.m4a)"), gettext_noop("MKV (.mka)"), NULL },
        { gettext_noop("RIFF WAV (.wav)"), gettext_noop("fMP4 (.m4a)"), gettext_noop("MKV (.mka)"), NULL }
    };
    static const int row_counts[6] = { 4, 3, 4, 3, 3, 3 };
    int rows = row_counts[idx];
    int h = 18 + rows * 20 + 2;
    int top = 404 - h;
    Fl_Group *saved = Fl_Group::current();
    Fl_Group::current(tab);
    Fl_Group *g = new Fl_Group(14, top, 394, h, gettext("Container"));
    g->box(FL_ENGRAVED_FRAME);
    g->align(Fl_Align(FL_ALIGN_TOP_LEFT));
    g->labelsize(12);
    fl_g->container_groups_rec[idx] = g;
    fl_g->container_rows_rec[idx] = rows;
    for (int j = 0; j < rows; j++) {
        int x = 24;
        int w = 364;
        if (vorbis_ext_choice && j == 0) w = 76;
        Fl_Round_Button *r = new Fl_Round_Button(x, top + 15 + j * 20, w, 19, gettext(labels[idx][j]));
        r->type(102);
        r->down_box(FL_ROUND_DOWN_BOX);
        r->labelsize(12);
        r->callback((Fl_Callback *)container_radio_cb, (void *)(intptr_t)(idx * 10 + j));
        fl_g->container_radio_rec[idx][j] = r;
    }
    if (vorbis_ext_choice && fl_g->choice_rec_vorbis_ogg_ext == NULL) {
        int cy = top + 13;
        Fl_Choice *ch = new Fl_Choice(108, cy, 86, 22);
        ch->down_box(FL_BORDER_BOX);
        ch->labelsize(12);
        ch->textsize(12);
        ch->add(".ogg");
        ch->add(".oga");
        ch->value(cfg.vorbis_codec_rec.ogg_ext ? 1 : 0);
        ch->callback((Fl_Callback *)backlog_choice_rec_vorbis_ogg_ext_cb);
        fl_g->choice_rec_vorbis_ogg_ext = ch;
    }
    g->end();
    Fl_Group::current(saved);
    tab->init_sizes();
}

void backlog_apply_3d_buttons(Fl_Widget *w)
{
    if (w == NULL) return;
    if (Fl_Group *g = dynamic_cast<Fl_Group *>(w)) {
        for (int i = 0; i < g->children(); i++) {
            Fl_Widget *c = g->child(i);
            if (c != NULL) backlog_apply_3d_buttons(c);
        }
    }
    if (dynamic_cast<Fl_Choice *>(w) != NULL ||
        dynamic_cast<Fl_Menu_Button *>(w) != NULL ||
        dynamic_cast<Fl_Check_Button *>(w) != NULL ||
        dynamic_cast<Fl_Light_Button *>(w) != NULL ||
        dynamic_cast<Fl_Round_Button *>(w) != NULL ||
        dynamic_cast<Fl_Classic_3D_Button *>(w) != NULL ||
        dynamic_cast<Fl_Classic_Info_Button *>(w) != NULL ||
        dynamic_cast<Fl_Stream_Toggle_Button *>(w) != NULL) {
        return;
    }
    if (Fl_Button *b = dynamic_cast<Fl_Button *>(w)) {
        if (b->box() == FL_NO_BOX) return;
        b->box(FL_UP_BOX);
        b->down_box(FL_DOWN_BOX);
        b->redraw();
    }
}

/* The generated tab pages use the original 434 px coordinate system.  The
   settings window is back at its original 430 px width; scaling is only
   needed if a future layout makes the tab container wider than the base. */
static void backlog_scale_settings_content(void)
{
    if (fl_g == NULL || fl_g->Settings == NULL) return;
    Fl_Tabs *tabs = fl_g->Settings;
    const int new_w = tabs->w();
    const int old_w = 434;
    if (new_w <= old_w) return;
    for (int i = 0; i < tabs->children(); i++) {
        Fl_Group *page = tabs->child(i)->as_group();
        if (page == NULL) continue;
        page->resize(0, page->y(), new_w, page->h());
        page->init_sizes();
    }
    tabs->init_sizes();
}

void init_backlog_gui(void)
{
    static bool created = false;

    if (created) {
        backlog_apply_3d_buttons(fl_g->window_cfg);
    backlog_apply_3d_buttons(fl_g->window_stream_codec_settings);
    backlog_apply_3d_buttons(fl_g->window_rec_codec_settings);
    backlog_apply_3d_buttons(fl_g->window_mixer);
    sync_backlog_gui();
        return;
    }
    created = true;
    backlog_scale_settings_content();

    // ------------------------------------------------------------------
    // 13-band equalizer: reposition existing 10 bands and add 12/20/24 kHz
    // ------------------------------------------------------------------
    Fl_My_Value_Slider *sliders[10] = {fl_g->equalizerSlider1, fl_g->equalizerSlider2, fl_g->equalizerSlider3, fl_g->equalizerSlider4, fl_g->equalizerSlider5,
                                       fl_g->equalizerSlider6, fl_g->equalizerSlider7, fl_g->equalizerSlider8, fl_g->equalizerSlider9, fl_g->equalizerSlider10};
    Fl_Text_Display *gains[10] = {fl_g->equalizerGain1, fl_g->equalizerGain2, fl_g->equalizerGain3, fl_g->equalizerGain4, fl_g->equalizerGain5,
                                  fl_g->equalizerGain6, fl_g->equalizerGain7, fl_g->equalizerGain8, fl_g->equalizerGain9, fl_g->equalizerGain10};
    Fl_Group *eq_group = (Fl_Group *)fl_g->equalizerSlider1->parent();
    Fl_Group *dsp_tab = (Fl_Group *)eq_group->parent();

    /* 13 sliders, 28 px pitch, centered inside the equalizer group (30..401) */
    for (int i = 0; i < 10; i++) {
        int sx = 40 + i * 28;
        sliders[i]->resize(sx, 105, 15, 150);
        sliders[i]->labelsize(9);
        // Center each gain label over its slider (slider center = sx + 7.5)
        gains[i]->resize(sx - 7, 105, 30, 10);
        gains[i]->labelsize(9);
    }

    Fl_Group *saved_current = Fl_Group::current();
    Fl_Group::current(eq_group);

    for (int i = 10; i < 13; i++) {
        int sx = 40 + i * 28;
        const char *label = (i == 10) ? "16kHz" : ((i == 11) ? "20kHz" : "24kHz");
        Fl_Text_Display *gain = new Fl_Text_Display(sx - 7, 105, 30, 10, "+0.0");
        gain->box(FL_NO_BOX);
        gain->labelsize(9);

        Fl_My_Value_Slider *slider = new Fl_My_Value_Slider(sx, 105, 15, 150, label);
        slider->type(4);
        slider->box(FL_NO_BOX);
        slider->color(FL_BACKGROUND_COLOR);
        slider->selection_color(FL_BACKGROUND_COLOR);
        slider->labeltype(FL_NORMAL_LABEL);
        slider->labelfont(0);
        slider->labelsize(9);
        slider->labelcolor(FL_FOREGROUND_COLOR);
        slider->minimum(15);
        slider->maximum(-15);
        slider->step(0.1);
        slider->slider_size(0.151515);
        slider->callback((Fl_Callback *)slider_equalizer_generic_cb);
        slider->align(Fl_Align(FL_ALIGN_BOTTOM));
        slider->when(FL_WHEN_CHANGED);
        slider->default_value = 0.0;

        if (i == 10) {
            fl_g->equalizerGain11 = gain;
            fl_g->equalizerSlider11 = slider;
        }
        else if (i == 11) {
            fl_g->equalizerGain12 = gain;
            fl_g->equalizerSlider12 = slider;
        }
        else {
            fl_g->equalizerGain13 = gain;
            fl_g->equalizerSlider13 = slider;
        }
    }
    eq_group->init_sizes();

    // ------------------------------------------------------------------
    // Global lowpass filter (DSP tab)
    // ------------------------------------------------------------------
    Fl_Group::current(dsp_tab);
    Fl_Group *lp_group = new Fl_Group(30, 598, 371, 44);
    lp_group->box(FL_ENGRAVED_FRAME);
    lp_group->labelsize(12);

    fl_g->check_dsp_lowpass_enable = new Fl_Check_Button(44, 608, 114, 24, gettext("Lowpass"));
    fl_g->check_dsp_lowpass_enable->down_box(FL_DOWN_BOX);
    fl_g->check_dsp_lowpass_enable->labelsize(12);
    fl_g->check_dsp_lowpass_enable->tooltip("Enable the steep lowpass filter");
    fl_g->check_dsp_lowpass_enable->callback((Fl_Callback *)check_dsp_lowpass_enable_widget_cb);

    fl_g->choice_dsp_lowpass = new Fl_Input_Choice(164, 608, 224, 24);
    fl_g->choice_dsp_lowpass->align(Fl_Align(FL_ALIGN_LEFT));
    fl_g->choice_dsp_lowpass->labelsize(12);
    fl_g->choice_dsp_lowpass->textsize(12);
    fl_g->choice_dsp_lowpass->tooltip("Lowpass cutoff (free entry, e.g. 16000 or 16 kHz); shown in Hz.");
    fl_g->choice_dsp_lowpass->input()->when(FL_WHEN_ENTER_KEY | FL_WHEN_RELEASE);
    fl_g->choice_dsp_lowpass->callback((Fl_Callback *)choice_dsp_lowpass_widget_cb);
    backlog_add_lowpass_items(fl_g->choice_dsp_lowpass);
    lp_group->end();
    dsp_tab->init_sizes();

    // ------------------------------------------------------------------
    // FLAC compression level sliders (stream + rec codec windows)
    // ------------------------------------------------------------------
    {
        Fl_Group *flac_tab = fl_g->tab_stream_flac;
        Fl_Group::current(flac_tab);
        Fl_Group *comp_group = new Fl_Group(14, 126, 394, 58, gettext("Compression level (0-8)"));
        comp_group->box(FL_ENGRAVED_FRAME);
        comp_group->align(Fl_Align(FL_ALIGN_TOP_LEFT));
        comp_group->labelsize(12);

        fl_g->text_stream_flac_compression = new Fl_Text_Display(54, 144, 30, 28, "5");
        fl_g->text_stream_flac_compression->box(FL_NO_BOX);
        fl_g->text_stream_flac_compression->labelsize(12);
        fl_g->text_stream_flac_compression->textsize(12);
        fl_g->text_stream_flac_compression->hide();

        fl_g->slider_stream_flac_compression = new Fl_Value_Slider(54, 144, 334, 28);
        fl_g->slider_stream_flac_compression->type(FL_HORIZONTAL);
        fl_g->slider_stream_flac_compression->range(0, 8);
        fl_g->slider_stream_flac_compression->step(1);
        fl_g->slider_stream_flac_compression->value(5);
        fl_g->slider_stream_flac_compression->labelsize(12);
        fl_g->slider_stream_flac_compression->textsize(12);
        fl_g->slider_stream_flac_compression->tooltip("FLAC compression level: 0 = fastest, 8 = smallest files");
        fl_g->slider_stream_flac_compression->callback((Fl_Callback *)slider_stream_flac_compression_widget_cb);
        comp_group->end();
        flac_tab->init_sizes();
    }
    {
        Fl_Group *flac_tab = fl_g->tab_rec_flac;
        Fl_Group::current(flac_tab);
        Fl_Group *comp_group = new Fl_Group(14, 126, 394, 58, gettext("Compression level (0-8)"));
        comp_group->box(FL_ENGRAVED_FRAME);
        comp_group->align(Fl_Align(FL_ALIGN_TOP_LEFT));
        comp_group->labelsize(12);

        fl_g->text_rec_flac_compression = new Fl_Text_Display(54, 144, 30, 28, "5");
        fl_g->text_rec_flac_compression->box(FL_NO_BOX);
        fl_g->text_rec_flac_compression->labelsize(12);
        fl_g->text_rec_flac_compression->textsize(12);
        fl_g->text_rec_flac_compression->hide();

        fl_g->slider_rec_flac_compression = new Fl_Value_Slider(54, 144, 334, 28);
        fl_g->slider_rec_flac_compression->type(FL_HORIZONTAL);
        fl_g->slider_rec_flac_compression->range(0, 8);
        fl_g->slider_rec_flac_compression->step(1);
        fl_g->slider_rec_flac_compression->value(5);
        fl_g->slider_rec_flac_compression->labelsize(12);
        fl_g->slider_rec_flac_compression->textsize(12);
        fl_g->slider_rec_flac_compression->tooltip("FLAC compression level: 0 = fastest, 8 = smallest files");
        fl_g->slider_rec_flac_compression->callback((Fl_Callback *)slider_rec_flac_compression_widget_cb);
        comp_group->end();
        flac_tab->init_sizes();
    }

    /* Both FLAC codec pages use the info button to toggle a compact popup
       compression table; no inline table remains on the recording page. */
    {
        Fl_Group *saved = Fl_Group::current();
        flac_stream_table_window = new Fl_My_Double_Window(414, 190, gettext("FLAC compression table"));
        flac_stream_table_window->box(FL_FLAT_BOX);
        flac_stream_table_window->color(FL_BACKGROUND_COLOR);
        Fl_Group::current(flac_stream_table_window);
        add_flac_test_table(flac_stream_table_window, 16, 0);
        flac_stream_table_window->end();
        flac_stream_table_window->hide();

        flac_rec_table_window = new Fl_My_Double_Window(414, 190, gettext("FLAC compression table"));
        flac_rec_table_window->box(FL_FLAT_BOX);
        flac_rec_table_window->color(FL_BACKGROUND_COLOR);
        Fl_Group::current(flac_rec_table_window);
        add_flac_test_table(flac_rec_table_window, 16, 0);
        flac_rec_table_window->end();
        flac_rec_table_window->hide();

        Fl_Group *comp_group = (Fl_Group *)fl_g->slider_stream_flac_compression->parent();
        if (comp_group != NULL) {
            Fl_Group::current(comp_group);
            Fl_Classic_Info_Button *info = new Fl_Classic_Info_Button(24, 147, 22, 22);
            info->tooltip(gettext("Show/hide the FLAC compression table (ratio, saved, CPU load per level)"));
            info->callback((Fl_Callback *)flac_table_toggle_stream_widget_cb);
            fl_g->flac_info_stream = info;
            comp_group->init_sizes();
        }
        comp_group = (Fl_Group *)fl_g->slider_rec_flac_compression->parent();
        if (comp_group != NULL) {
            Fl_Group::current(comp_group);
            Fl_Classic_Info_Button *info = new Fl_Classic_Info_Button(24, 147, 22, 22);
            info->tooltip(gettext("Show/hide the FLAC compression table (ratio, saved, CPU load per level)"));
            info->callback((Fl_Callback *)flac_table_toggle_rec_widget_cb);
            fl_g->flac_info_rec = info;
            comp_group->init_sizes();
        }
        Fl_Group::current(saved);
        fl_g->tab_stream_flac->init_sizes();
        fl_g->tab_rec_flac->init_sizes();
    }

    // ------------------------------------------------------------------
    // Codec specific bitrate fields (MP3, OGG/Vorbis, Opus), editable
    // dropdowns synchronised with the main window bitrate fields.
    // ------------------------------------------------------------------
    {
        struct BitrateWidgetDef {
            Fl_Group *tab;
            Fl_Input_Choice **slot;
        };
        BitrateWidgetDef defs[6] = {
            {fl_g->tab_stream_mp3, &fl_g->choice_stream_mp3_bitrate},
            {fl_g->tab_stream_ogg, &fl_g->choice_stream_ogg_bitrate},
            {fl_g->tab_stream_opus, &fl_g->choice_stream_opus_bitrate},
            {fl_g->tab_rec_mp3, &fl_g->choice_rec_mp3_bitrate},
            {fl_g->tab_rec_ogg, &fl_g->choice_rec_ogg_bitrate},
            {fl_g->tab_rec_opus, &fl_g->choice_rec_opus_bitrate},
        };
        for (int i = 0; i < 6; i++) {
            Fl_Group::current(defs[i].tab);
            Fl_Input_Choice *ch = new Fl_Input_Choice(110, 344, 235, 22, "Bitrate");
            ch->align(Fl_Align(FL_ALIGN_LEFT));
            ch->labelsize(12);
            ch->textsize(12);
            ch->down_box(FL_BORDER_BOX);
            ch->tooltip("Bitrate for this codec in kbps. Pick a value from the list or type a custom bitrate.");
            ch->callback((Fl_Callback *)choice_codec_bitrate_widget_cb);
            *defs[i].slot = ch;
        }
    }

    // MP3 [ ] VBRold next to [ ] Force inside the VBR group
    {
        Fl_Group *vg = (Fl_Group *)fl_g->choice_stream_mp3_vbr_quality->parent();
        Fl_Group::current(vg);
        Fl_Check_Button *c = new Fl_Check_Button(50, 160, 50, 18, "VBRold");
        c->down_box(FL_DOWN_BOX);
        c->labelsize(12);
        c->tooltip("Use the old VBR quality mode (vbr_rh)");
        c->callback((Fl_Callback *)backlog_check_mp3_vbr_old_cb);
        fl_g->check_stream_mp3_vbr_old = c;
        Fl_Group::current(saved_current);
    }
    {
        Fl_Group *vg = (Fl_Group *)fl_g->choice_rec_mp3_vbr_quality->parent();
        Fl_Group::current(vg);
        Fl_Check_Button *c = new Fl_Check_Button(50, 160, 50, 18, "VBRold");
        c->down_box(FL_DOWN_BOX);
        c->labelsize(12);
        c->tooltip("Use the old VBR quality mode (vbr_rh)");
        c->callback((Fl_Callback *)backlog_check_rec_mp3_vbr_old_cb);
        fl_g->check_rec_mp3_vbr_old = c;
        Fl_Group::current(saved_current);
    }

    // WAV 8 bit and 32 bit float radio buttons
    {
        Fl_Group *wg = (Fl_Group *)fl_g->radio_rec_wav_bit_depth_16->parent();
        Fl_Group::current(wg);
        Fl_Round_Button *r8 = new Fl_Round_Button(30, 64, 54, 20, gettext("8 bit"));
        r8->type(102);
        r8->down_box(FL_ROUND_DOWN_BOX);
        r8->labelsize(12);
        r8->callback((Fl_Callback *)backlog_radio_wav_u8_cb);
        fl_g->radio_rec_wav_bit_depth_u8 = r8;

        Fl_Round_Button *rf = new Fl_Round_Button(200, 101, 145, 20, gettext("32 bit (float)"));
        rf->type(102);
        rf->down_box(FL_ROUND_DOWN_BOX);
        rf->labelsize(12);
        rf->callback((Fl_Callback *)backlog_radio_wav_f32_cb);
        fl_g->radio_rec_wav_bit_depth_f32 = rf;
        Fl_Group::current(saved_current);
        Fl_Group::current(wg);
        Fl_Round_Button *r4 = new Fl_Round_Button(30, 101, 150, 18, gettext("4 bit"));
        r4->type(102);
        r4->down_box(FL_ROUND_DOWN_BOX);
        r4->labelsize(12);
        r4->deactivate();
        fl_g->radio_rec_wav_bit_depth_4 = r4;
        Fl_Group::current(saved_current);
    }

    // WAV recording payload codec: PCM (integer or float via bit depth), IMA-ADPCM, MS-ADPCM,
    // A-law, u-law or GSM 6.10.  PCM bit depth radios stay active only for PCM.
    {
        Fl_Group::current(fl_g->tab_rec_wav);
        Fl_Group *cg = new Fl_Group(14, 128, 394, 58, gettext("Codec"));
        cg->box(FL_ENGRAVED_FRAME);
        cg->align(Fl_Align(FL_ALIGN_TOP_LEFT));
        cg->labelsize(12);

        Fl_Choice *c = new Fl_Choice(24, 145, 240, 24);
        c->down_box(FL_BORDER_BOX);
        c->labelsize(12);
        c->textsize(12);
        c->add(gettext("PCM"));
        c->add(gettext("IMA-ADPCM"));
        c->add(gettext("MS-ADPCM"));
        c->add(gettext("A-law"));
        c->add(gettext("u-law"));
        c->add(gettext("GSM 6.10"));
        c->tooltip(gettext("WAV payload codec. PCM/float uses the bit depth radios; compressed codecs are written in codec blocks (GSM 6.10 is mono)."));
        c->callback((Fl_Callback *)backlog_choice_rec_wav_codec_cb);
        fl_g->choice_rec_wav_codec = c;
        cg->end();
        fl_g->tab_rec_wav->init_sizes();
        Fl_Group::current(saved_current);
    }

    // Experimental WAV streaming page (created at runtime; the WAV* tab is
    // an integrated PCM/float muxer, not a passthrough of another codec)
    {
        Fl_Group::current(fl_g->tabs_stream_codec_settings);
        Fl_Group *wav_tab = new Fl_Group(5, 20, 410, 544, gettext("WAV*"));
        wav_tab->hide();
        fl_g->tab_stream_wav = wav_tab;

        { fl_g->check_stream_wav_enable = new Fl_Check_Button(24, 24, 360, 24, gettext("enable experimental WAV streaming"));
          fl_g->check_stream_wav_enable->down_box(FL_DOWN_BOX);
          fl_g->check_stream_wav_enable->labelsize(12);
          fl_g->check_stream_wav_enable->callback((Fl_Callback *)check_stream_wav_enable_cb);
        }

        Fl_Group *wg = new Fl_Group(14, 76, 394, 66, gettext("Bit depth"));
        wg->box(FL_ENGRAVED_FRAME);
        wg->align(Fl_Align(FL_ALIGN_TOP_LEFT));
        wg->labelsize(12);

        Fl_Round_Button *r4 = new Fl_Round_Button(34, 57, 100, 24, gettext("4 bit"));
        r4->type(102);
        r4->down_box(FL_ROUND_DOWN_BOX);
        r4->labelsize(14);
        r4->deactivate();
        fl_g->radio_stream_wav_bit_depth_4 = r4;

        Fl_Round_Button *r8 = new Fl_Round_Button(164, 57, 100, 24, gettext("8 bit"));
        r8->type(102);
        r8->down_box(FL_ROUND_DOWN_BOX);
        r8->labelsize(14);
        r8->callback((Fl_Callback *)backlog_radio_stream_wav_u8_cb);
        fl_g->radio_stream_wav_bit_depth_u8 = r8;

        Fl_Round_Button *r16 = new Fl_Round_Button(294, 57, 100, 24, gettext("16 bit"));
        r16->type(102);
        r16->down_box(FL_ROUND_DOWN_BOX);
        r16->labelsize(14);
        r16->callback((Fl_Callback *)backlog_radio_stream_wav_16_cb);
        fl_g->radio_stream_wav_bit_depth_16 = r16;

        Fl_Round_Button *r24 = new Fl_Round_Button(34, 81, 100, 24, gettext("24 bit"));
        r24->type(102);
        r24->down_box(FL_ROUND_DOWN_BOX);
        r24->labelsize(14);
        r24->callback((Fl_Callback *)backlog_radio_stream_wav_24_cb);
        fl_g->radio_stream_wav_bit_depth_24 = r24;

        Fl_Round_Button *r32 = new Fl_Round_Button(164, 81, 100, 24, gettext("32 bit"));
        r32->type(102);
        r32->down_box(FL_ROUND_DOWN_BOX);
        r32->labelsize(14);
        r32->callback((Fl_Callback *)backlog_radio_stream_wav_32_cb);
        fl_g->radio_stream_wav_bit_depth_32 = r32;

        Fl_Round_Button *rf = new Fl_Round_Button(292, 81, 116, 24, gettext("32 bit (float)"));
        rf->type(102);
        rf->down_box(FL_ROUND_DOWN_BOX);
        rf->labelsize(14);
        rf->callback((Fl_Callback *)backlog_radio_stream_wav_f32_cb);
        fl_g->radio_stream_wav_bit_depth_f32 = rf;

        wg->end();

        Fl_Group *cg = new Fl_Group(14, 181, 394, 58, gettext("Codec"));
        cg->box(FL_ENGRAVED_FRAME);
        cg->align(Fl_Align(FL_ALIGN_TOP_LEFT));
        cg->labelsize(12);
        Fl_Choice *wc = new Fl_Choice(24, 198, 190, 24);
        wc->down_box(FL_BORDER_BOX);
        wc->labelsize(12);
        wc->textsize(12);
        wc->add(gettext("PCM"));
        wc->add(gettext("IMA-ADPCM (experimental)"));
        wc->add(gettext("A-law (experimental)"));
        wc->add(gettext("u-law (experimental)"));
        wc->add(gettext("GSM 6.10 (experimental)"));
        wc->callback((Fl_Callback *)backlog_choice_stream_wav_codec_cb);
        fl_g->choice_stream_wav_codec = wc;
        fl_g->check_stream_wav_extra_codecs = new Fl_Check_Button(24, 198, 180, 24, gettext("Experimental codecs"));
        fl_g->check_stream_wav_extra_codecs->down_box(FL_DOWN_BOX);
        fl_g->check_stream_wav_extra_codecs->labelsize(14);
        fl_g->check_stream_wav_extra_codecs->callback((Fl_Callback *)check_stream_wav_extra_codecs_cb);
        {
            int maxw = 0;
            fl_font(FL_HELVETICA, 12);
            const Fl_Menu_Item *wm = wc->menu();
            if (wm != NULL) {
                for (int i = 0; wm[i].text != NULL; i++) {
                    int tw = 0, th = 0;
                    fl_measure(wm[i].text, tw, th, 0);
                    if (tw > maxw) maxw = tw;
                }
            }
            const char *extra_lbl = gettext("Experimental codecs");
            int cw = 0, ch = 0;
            fl_font(FL_HELVETICA, 14);
            fl_measure(extra_lbl, cw, ch, 0);
            int available = 398 - 24;
            int choice_w = maxw + 24;
            int cb_need = cw + 26;
            int gap = 6;
            if (choice_w + gap + cb_need > available) {
                choice_w = maxw + 20;
                gap = 4;
                if (choice_w + gap + cb_need > available) {
                    choice_w = maxw + 18;
                    gap = 2;
                }
            }
            if (choice_w < 110) choice_w = 110;
            int cb_x = 24 + choice_w + gap;
            int cb_w = 398 - cb_x;
            if (cb_w < 80) cb_w = 80;
            wc->resize(24, 198, choice_w, 24);
            fl_g->check_stream_wav_extra_codecs->resize(cb_x, 198, cb_w, 24);
        }
        cg->end();

        /* fMP4 PCM byte order: only shown for PCM (hidden for extra codecs). */
        Fl_Group *eg = new Fl_Group(14, 242, 394, 26);
        eg->box(FL_NO_BOX);
        {
            Fl_Box *elbl = new Fl_Box(24, 243, 150, 24, gettext("PCM byte order"));
            elbl->box(FL_NO_BOX);
            elbl->align(Fl_Align(FL_ALIGN_LEFT | FL_ALIGN_INSIDE));
            elbl->labelsize(12);
            elbl->labelcolor(FL_FOREGROUND_COLOR);
            fl_g->label_stream_wav_endianness = elbl;
            Fl_Choice *ec = new Fl_Choice(180, 243, 228, 24);
            ec->down_box(FL_BORDER_BOX);
            ec->labelsize(12);
            ec->textsize(12);
            ec->add(gettext("Standard (LE to BE convert)"));
            ec->add(gettext("Force LE"));
            ec->value(cfg.wav_codec_stream.pcm_endianness ? 1 : 0);
            ec->callback((Fl_Callback *)backlog_choice_stream_wav_endianness_cb);
            fl_g->choice_stream_wav_endianness = ec;
        }
        eg->end();
        fl_g->group_stream_wav_endianness = eg;

        wav_tab->end();
        Fl_Group::current(saved_current);
    }

    /* Global codec selection and codec tabs share the same order:
       MP3, AAC, VORBIS, OPUS, FLAC (+ WAV for recording).  The widgets were
       created in historical order, so move them into the visible order. */
    {
        Fl_Widget *stream_order[6] = {
            fl_g->tab_stream_mp3, fl_g->tab_stream_aac, fl_g->tab_stream_opus,
            fl_g->tab_stream_ogg, fl_g->tab_stream_flac, fl_g->tab_stream_wav
        };
        for (int i = 0; i < 6; i++) {
            fl_g->tabs_stream_codec_settings->insert(*stream_order[i], i);
        }
        Fl_Widget *rec_order[6] = {
            fl_g->tab_rec_mp3, fl_g->tab_rec_aac, fl_g->tab_rec_opus,
            fl_g->tab_rec_ogg, fl_g->tab_rec_flac, fl_g->tab_rec_wav
        };
        for (int i = 0; i < 6; i++) {
            fl_g->tabs_rec_codec_settings->insert(*rec_order[i], i);
        }
        fl_g->tabs_stream_codec_settings->redraw();
        fl_g->tabs_rec_codec_settings->redraw();
    }

    // Re-layout the codec pages
    backlog_layout_mp3(0);
    backlog_layout_mp3(1);
    backlog_layout_vorbis(0);
    backlog_layout_vorbis(1);
    backlog_layout_opus(0);
    backlog_layout_opus(1);
    backlog_layout_aac(0);
    backlog_layout_aac(1);
    backlog_layout_wav();
    backlog_layout_flac(0);
    backlog_layout_flac(1);

    // Streaming protocol selection on every codec page (each codec bundles
    // classic progressive streaming with the supported HLS/DASH
    // variants in one "Streaming protocols" box).
    {
        Fl_Group *g = backlog_protocol_group(fl_g->tab_stream_mp3, 3, 288);
        stream_protocol_groups[0] = g;
        Fl_Group::current(g);
        fl_g->check_stream_mp3_classic = backlog_protocol_check(304, "Classic progressive stream (/mount)",
            "", (Fl_Callback *)check_stream_mp3_classic_cb);
        fl_g->check_stream_mp3_hls = backlog_protocol_check(332, "HLS (ES, /mount/hls.m3u8)",
            "", (Fl_Callback *)check_stream_mp3_hls_cb);
        fl_g->check_stream_mp3_dash = backlog_protocol_check(354, "DASH (ES, /mount/manifest.mpd)",
            "", (Fl_Callback *)check_stream_mp3_dash_cb);
        /* Classic MP3 container switch, inline behind line 1. */
        {
            Fl_Check_Button *c = new Fl_Check_Button(0, 304, 120, 20, gettext("Use fMP4"));
            c->down_box(FL_DOWN_BOX);
            c->labelsize(12);
            c->callback((Fl_Callback *)check_stream_mp3_classic_fmp4_cb);
            int lw = backlog_text_width(c->label());
            int x = backlog_inline_x(fl_g->check_stream_mp3_classic, "Use fMP4", 18 + lw + 6);
            fl_g->check_stream_mp3_classic->resize(24, 304, x - 24 - 4, 20);
            c->resize(x, 304, 18 + lw + 6, 20);
            g->add(c);
            fl_g->check_stream_mp3_classic_fmp4 = c;
        }
        /* HLS/DASH container (default ES), grouped by the same thin curly
           brace as on the Opus page: half a line gap after the classic row,
           the switch directly behind the brace. */
        {
            int hw = backlog_text_width(fl_g->check_stream_mp3_hls->label());
            int dw = backlog_text_width(fl_g->check_stream_mp3_dash->label());
            int mw = hw > dw ? hw : dw;
            int brace_w = 14;
            Fl_Thin_Brace *brace = new Fl_Thin_Brace(24, 331, brace_w, 44);
            brace->labelcolor(FL_FOREGROUND_COLOR);
            Fl_Check_Button *c = new Fl_Check_Button(0, 343, 120, 20, gettext("Use fMP4"));
            c->down_box(FL_DOWN_BOX);
            c->labelsize(12);
            c->callback((Fl_Callback *)check_stream_mp3_hls_fmp4_cb);
            int lw = backlog_text_width(c->label());
            int cw = 18 + lw + 6;
            int brace_x = 24 + 15 + mw + 6;  /* 2 characters right of the widest HLS/DASH label */
            int control_x = brace_x + brace_w + 8;
            if (control_x + cw > 400) {
                control_x = 400 - cw;
                brace_x = control_x - brace_w - 8;
            }
            int ctl_w = brace_x - 24;
            fl_g->check_stream_mp3_hls->resize(24, 332, ctl_w, 20);
            fl_g->check_stream_mp3_dash->resize(24, 354, ctl_w, 20);
            brace->position(brace_x, 331);
            c->resize(control_x, 343, cw, 20);
            g->add(brace);
            g->add(c);
            fl_g->check_stream_mp3_hls_fmp4 = c;
        }
        g->end();
    }
    {
        Fl_Group *g = backlog_protocol_group(fl_g->tab_stream_aac, 3, 222);
        stream_protocol_groups[3] = g;
        Fl_Group::current(g);
        Fl_Check_Button *aac_proto[3] = {
            fl_g->check_stream_aac_classic, fl_g->check_stream_aac_hls,
            fl_g->check_stream_aac_dash
        };
        for (int i = 0; i < 3; i++) {
            if (aac_proto[i] == NULL) continue;
            if (aac_proto[i]->parent() != NULL) aac_proto[i]->parent()->remove(aac_proto[i]);
            g->add(aac_proto[i]);
            aac_proto[i]->resize(24, 238 + i * 22, 374, 20);
            aac_proto[i]->labelsize(12);
            aac_proto[i]->down_box(FL_DOWN_BOX);
            aac_proto[i]->tooltip(NULL);
        }
        /* Classic AAC container switch, inline behind line 1. */
        if (fl_g->check_stream_aac_mp4 != NULL && fl_g->check_stream_aac_classic != NULL) {
            Fl_Check_Button *inline_c = fl_g->check_stream_aac_mp4;
            if (inline_c->parent() != NULL) inline_c->parent()->remove(inline_c);
            g->add(inline_c);
            inline_c->copy_label(gettext("Use fMP4"));
            inline_c->labelsize(12);
            inline_c->down_box(FL_DOWN_BOX);
            inline_c->tooltip(NULL);
            int lw = backlog_text_width(inline_c->label());
            int x = backlog_inline_x(fl_g->check_stream_aac_classic, "Use fMP4", 18 + lw + 6);
            fl_g->check_stream_aac_classic->resize(24, 238, x - 24 - 4, 20);
            inline_c->resize(x, 238, 18 + lw + 6, 20);
        }
        g->end();
        fl_g->tab_stream_aac->init_sizes();
    }
    {
        Fl_Group *g = backlog_protocol_group(fl_g->tab_stream_ogg, 3, 222);
        stream_protocol_groups[1] = g;
        Fl_Group::current(g);
        fl_g->check_stream_vorbis_classic = backlog_protocol_check(238, "Classic progressive stream (/mount)",
            "", (Fl_Callback *)check_stream_vorbis_classic_cb);
        fl_g->check_stream_vorbis_hls = backlog_protocol_check(260, "HLS (WebM, /mount/hls.m3u8, experimental)",
            "", (Fl_Callback *)check_stream_vorbis_hls_cb);
        fl_g->check_stream_vorbis_dash = backlog_protocol_check(282, "DASH (WebM, /mount/manifest.mpd)",
            "", (Fl_Callback *)check_stream_vorbis_dash_cb);
        {
            Fl_Check_Button *webm = new Fl_Check_Button(0, 238, 120, 20, gettext("Use WebM"));
            webm->down_box(FL_DOWN_BOX);
            webm->labelsize(12);
            webm->callback((Fl_Callback *)check_stream_vorbis_webm_cb);
            int lw = backlog_text_width(webm->label());
            int x = backlog_inline_x(fl_g->check_stream_vorbis_classic, "Use WebM", 18 + lw + 6);
            fl_g->check_stream_vorbis_classic->resize(24, 238, x - 24 - 4, 20);
            webm->resize(x, 238, 18 + lw + 6, 20);
            g->add(webm);
            fl_g->check_stream_vorbis_webm = webm;
        }
        g->end();
    }
    {
        Fl_Group *g = backlog_protocol_group(fl_g->tab_stream_opus, 4, 222);
        stream_protocol_groups[2] = g;
        Fl_Group::current(g);
        fl_g->check_stream_opus_classic = backlog_protocol_check(238, "Classic progressive stream (/mount)",
            "", (Fl_Callback *)check_stream_opus_classic_cb);
        fl_g->check_stream_opus_hls = backlog_protocol_check(266, "HLS (/mount/hls.m3u8)",
            "", (Fl_Callback *)check_stream_opus_hls_cb);
        fl_g->check_stream_opus_dash = backlog_protocol_check(288, "DASH (/mount/manifest.mpd)",
            "", (Fl_Callback *)check_stream_opus_dash_cb);
        /* Classic Opus container selection (native Ogg / fMP4 / WebM),
           directly behind line 1. */
        {
            int cw = 86;
            int x = backlog_inline_x(fl_g->check_stream_opus_classic, "", cw);
            fl_g->check_stream_opus_classic->resize(24, 238, x - 24 - 4, 20);
            Fl_Choice *cc = new Fl_Choice(x, 234, cw, 22);
            cc->down_box(FL_BORDER_BOX);
            cc->labelsize(12);
            cc->textsize(12);
            cc->add(gettext("Ogg"));
            cc->add(gettext("fMP4"));
            cc->add(gettext("WebM"));
            cc->value(cfg.opus_codec_stream.classic_container == 1 ? 1 :
                      (cfg.opus_codec_stream.classic_container == 2 ? 2 : 0));
            cc->callback((Fl_Callback *)choice_stream_opus_classic_container_cb);
            fl_g->choice_stream_opus_classic_container = cc;
        }
        /* HLS/DASH container selection to the right of lines 2 and 3,
           grouped visually by a curly brace. No "Container" label/row 4. */
        {
            int hw = backlog_text_width(fl_g->check_stream_opus_hls->label());
            int dw = backlog_text_width(fl_g->check_stream_opus_dash->label());
            int mw = hw > dw ? hw : dw;
            int brace_w = 14;
            int choice_w = 82;
            /* Half a character after the DASH label; keep the previous
               distance from the brace to the HLS/DASH container choice.
               fl_measure overestimates the drawn label end slightly, so the
               measured value is corrected by 12 px to land ~4 px after it. */
            int brace_x = 24 + 15 + mw + 6;  /* +2 characters to the right: no overlap with DASH label */
            int choice_x = brace_x + brace_w + 8;
            if (choice_x + choice_w > 400) {
                choice_x = 400 - choice_w;
                brace_x = choice_x - brace_w - 8;
            }
            int ctl_w = brace_x - 24;
            fl_g->check_stream_opus_hls->resize(24, 266, ctl_w, 20);
            fl_g->check_stream_opus_dash->resize(24, 288, ctl_w, 20);
            Fl_Thin_Brace *brace = new Fl_Thin_Brace(brace_x, 265, brace_w, 44);  /* exactly two HLS/DASH text lines high */
            brace->labelcolor(FL_FOREGROUND_COLOR);
            fl_g->box_stream_opus_brace = brace;
            Fl_Choice *oc = new Fl_Choice(choice_x, 276, choice_w, 22);
            oc->down_box(FL_BORDER_BOX);
            oc->labelsize(12);
            oc->textsize(12);
            oc->add(gettext("fMP4"));
            oc->add(gettext("WebM"));
            oc->value(cfg.opus_codec_stream.container ? 1 : 0);
            oc->callback((Fl_Callback *)choice_stream_opus_container_cb);
            fl_g->choice_stream_opus_container = oc;
        }
        fl_g->label_stream_opus_container = NULL;
        g->end();
    }
    {
        Fl_Group *g = backlog_protocol_group(fl_g->tab_stream_flac, 3, 222);
        stream_protocol_groups[4] = g;
        Fl_Group::current(g);
        fl_g->check_stream_flac_classic = backlog_protocol_check(238, "Classic progressive stream (/mount)",
            "", (Fl_Callback *)check_stream_flac_classic_cb);
        fl_g->check_stream_flac_hls = backlog_protocol_check(260, "HLS (fMP4, /mount/hls.m3u8)",
            "", (Fl_Callback *)check_stream_flac_hls_cb);
        fl_g->check_stream_flac_dash = backlog_protocol_check(282, "DASH (fMP4, /mount/manifest.mpd)",
            "", (Fl_Callback *)check_stream_flac_dash_cb);
        {
            Fl_Check_Button *c = new Fl_Check_Button(0, 238, 120, 20, gettext("Use fMP4"));
            c->down_box(FL_DOWN_BOX); c->labelsize(12);
            c->callback((Fl_Callback *)check_stream_flac_fmp4_cb);
            int lw = backlog_text_width(c->label());
            int x = backlog_inline_x(fl_g->check_stream_flac_classic, "Use fMP4", 18 + lw + 6);
            fl_g->check_stream_flac_classic->resize(24, 238, x - 24 - 4, 20);
            c->resize(x, 238, 18 + lw + 6, 20);
            g->add(c);
            fl_g->check_stream_flac_fmp4 = c;
        }
        g->end();
    }
    {
        Fl_Group *g = backlog_protocol_group(fl_g->tab_stream_wav, 3, 292);
        stream_protocol_groups[5] = g;
        Fl_Group::current(g);
        fl_g->check_stream_wav_classic = backlog_protocol_check(308, "Classic progressive stream (/mount)",
            "", (Fl_Callback *)check_stream_wav_classic_cb);
        fl_g->check_stream_wav_hls = backlog_protocol_check(330, "HLS (fMP4, /mount/hls.m3u8, experimental)",
            "", (Fl_Callback *)check_stream_wav_hls_cb);
        fl_g->check_stream_wav_dash = backlog_protocol_check(352, "DASH (fMP4, /mount/manifest.mpd, experimental)",
            "", (Fl_Callback *)check_stream_wav_dash_cb);
        g->end();
    }
    Fl_Group::current(saved_current);

    // Shared "Filter" section at the bottom of every codec page
    backlog_add_filter_section(fl_g->tab_stream_mp3, fl_g->filter_stream[0]);
    backlog_add_filter_section(fl_g->tab_stream_ogg, fl_g->filter_stream[1]);
    backlog_add_filter_section(fl_g->tab_stream_opus, fl_g->filter_stream[2]);
    backlog_add_filter_section(fl_g->tab_stream_aac, fl_g->filter_stream[3]);
    backlog_add_filter_section(fl_g->tab_stream_flac, fl_g->filter_stream[4]);
    backlog_add_filter_section(fl_g->tab_stream_wav, fl_g->filter_stream[5]);
    backlog_add_filter_section(fl_g->tab_rec_mp3, fl_g->filter_rec[0]);
    backlog_add_filter_section(fl_g->tab_rec_ogg, fl_g->filter_rec[1]);
    backlog_add_filter_section(fl_g->tab_rec_opus, fl_g->filter_rec[2]);
    backlog_add_filter_section(fl_g->tab_rec_aac, fl_g->filter_rec[3]);
    backlog_add_filter_section(fl_g->tab_rec_flac, fl_g->filter_rec[4]);
    backlog_add_filter_section(fl_g->tab_rec_wav, fl_g->filter_rec[5]);

    /* Recording codec pages only: selectable container boxes. The streaming
       codec pages have no container box (protocol selection determines it). */
    {
        for (int i = 0; i < 6; i++) {
            fl_g->container_rows_rec[i] = 0;
            for (int j = 0; j < 4; j++) fl_g->container_radio_rec[i][j] = NULL;
        }
        backlog_add_rec_container_box(fl_g->tab_rec_mp3, 0, 0);
        backlog_add_rec_container_box(fl_g->tab_rec_aac, 1, 0);
        backlog_add_rec_container_box(fl_g->tab_rec_opus, 2, 0);
        backlog_add_rec_container_box(fl_g->tab_rec_ogg, 3, 1);
        backlog_add_rec_container_box(fl_g->tab_rec_flac, 4, 0);
        backlog_add_rec_container_box(fl_g->tab_rec_wav, 5, 0);
        if (fl_g->check_rec_aac_mp4 != NULL) {
            fl_g->check_rec_aac_mp4->hide();
        }
        sync_container_widgets();
    }

    // A tab change in the codec settings windows is a codec change.
    if (fl_g->tabs_stream_codec_settings != NULL) {
        fl_g->tabs_stream_codec_settings->callback((Fl_Callback *)tabs_stream_codec_settings_cb);
    }
    if (fl_g->tabs_rec_codec_settings != NULL) {
        fl_g->tabs_rec_codec_settings->callback((Fl_Callback *)tabs_rec_codec_settings_cb);
    }

    // Codec windows: remember the base layout so resizing scales proportionally
    {
        Fl_Tabs *codec_tabs[2] = { fl_g->tabs_stream_codec_settings, fl_g->tabs_rec_codec_settings };
        Fl_My_Double_Window *codec_wins[2] = { fl_g->window_stream_codec_settings, fl_g->window_rec_codec_settings };

        for (int t = 0; t < 2; t++) {
            if (codec_tabs[t] != NULL) {
                for (int i = 0; i < codec_tabs[t]->children(); i++) {
                    Fl_Group *pg = codec_tabs[t]->child(i)->as_group();
                    if (pg != NULL) {
                        pg->init_sizes();
                    }
                }
                codec_tabs[t]->init_sizes();
            }
            if (codec_wins[t] != NULL) {
                codec_wins[t]->resize_cb = backlog_codec_window_resize_cb;
                codec_wins[t]->resize_cb_data = codec_tabs[t];
            }
        }
    }

    /* Main window bitrate fields are editable too: commit typed values on Enter. */
    if (fl_g->choice_cfg_bitrate != NULL && fl_g->choice_cfg_bitrate->input() != NULL) {
        fl_g->choice_cfg_bitrate->input()->when(FL_WHEN_ENTER_KEY | FL_WHEN_RELEASE);
    }
    if (fl_g->choice_rec_bitrate != NULL && fl_g->choice_rec_bitrate->input() != NULL) {
        fl_g->choice_rec_bitrate->input()->when(FL_WHEN_ENTER_KEY | FL_WHEN_RELEASE);
    }

    Fl_Group::current(saved_current);

    fl_g->equalizerSlider11->redraw();
    fl_g->equalizerSlider12->redraw();

    sync_backlog_gui();
}

// Updates the samplerate drop down menu for the audio
// device the user has selected
void update_samplerates_list(void)
{
    int i;
    int *sr_list;
    char sr_asc[10];

    fl_g->choice_cfg_samplerate->clear();
    fl_g->choice_cfg_samplerate->textsize(14);

    sr_list = cfg.audio.pcm_list[cfg.audio.dev_num]->sr_list;

    for (i = 0; sr_list[i] != 0; i++) {
        snprintf(sr_asc, sizeof(sr_asc), "%dHz", sr_list[i]);
        fl_g->choice_cfg_samplerate->add(sr_asc);

        if (cfg.audio.samplerate == sr_list[i]) {
            fl_g->choice_cfg_samplerate->value(i);
        }
    }
    if (i == 0) {
        fl_g->choice_cfg_samplerate->add(_("dev. not supported"));
        fl_g->choice_cfg_samplerate->value(0);
    }
}

void update_channel_lists(void)
{
    int i;
    char ch_num_txt[16];

    int dev_num = cfg.audio.dev_num;
    int num_of_channels = cfg.audio.pcm_list[dev_num]->num_of_channels;

    fl_g->choice_cfg_left_channel->clear();
    fl_g->choice_cfg_left_channel->redraw();
    fl_g->choice_cfg_left_channel->textsize(14);
    fl_g->choice_cfg_right_channel->clear();
    fl_g->choice_cfg_right_channel->redraw();
    fl_g->choice_cfg_right_channel->textsize(14);

    for (i = 1; i <= num_of_channels; i++) {
        snprintf(ch_num_txt, sizeof(ch_num_txt), "%d", i);
        fl_g->choice_cfg_left_channel->add(ch_num_txt);
        fl_g->choice_cfg_right_channel->add(ch_num_txt);
    }

    fl_g->choice_cfg_left_channel->value(cfg.audio.left_ch - 1);
    fl_g->choice_cfg_right_channel->value(cfg.audio.right_ch - 1);

    fl_g->choice_cfg_left_channel2->clear();
    fl_g->choice_cfg_left_channel2->redraw();
    fl_g->choice_cfg_left_channel->textsize(14);
    fl_g->choice_cfg_right_channel2->clear();
    fl_g->choice_cfg_right_channel2->redraw();
    fl_g->choice_cfg_right_channel->textsize(14);

    if (cfg.audio.dev2_num >= 0) {
        dev_num = cfg.audio.dev2_num;
        num_of_channels = cfg.audio.pcm_list[dev_num]->num_of_channels;

        for (i = 1; i <= num_of_channels; i++) {
            snprintf(ch_num_txt, sizeof(ch_num_txt), "%d", i);
            fl_g->choice_cfg_left_channel2->add(ch_num_txt);
            fl_g->choice_cfg_right_channel2->add(ch_num_txt);
        }
        fl_g->choice_cfg_left_channel2->value(cfg.audio.left_ch2 - 1);
        fl_g->choice_cfg_right_channel2->value(cfg.audio.right_ch2 - 1);
    }
}

void write_log(const char *message, const char *path)
{
    int len;
    FILE *log_fd;
    char logtimestamp[32];
    char *infotxt;
    time_t current_time;
    struct tm *current_localtime;

    if (cfg.main.disable_log) {
        return;
    }

    /* if ((cfg.main.log_file != NULL) && (strlen(cfg.main.log_file) > 0)) {
     log_fd = fl_fopen(cfg.main.log_file, "ab");
     if (log_fd != NULL) {
         fprintf(log_fd, "%s", message);
         fclose(log_fd);
     }
    }
    */

    const char *log_file = path != NULL ? path : cfg.main.log_file;

    pthread_mutex_lock(&write_log_mutex);

    if ((log_file != NULL) && (strlen(log_file) > 0)) {
        current_time = time(NULL);
        current_localtime = localtime(&current_time);
        infotxt = strdup(message);
        log_fd = fl_fopen(log_file, "ab");
        if (log_fd != NULL) {
            strftime(logtimestamp, sizeof(logtimestamp), "%Y-%m-%d %H:%M:%S", current_localtime);
            if (strchr(infotxt, ':')) {
                strrpl(&infotxt, (char *)"\n", (char *)", ", MODE_ALL);
            }
            else {
                strrpl(&infotxt, (char *)"\n", (char *)" ", MODE_ALL);
            }

            strrpl(&infotxt, (char *)":,", (char *)": ", MODE_ALL);
            strrpl(&infotxt, (char *)"\t", (char *)"", MODE_ALL);

            len = int(strlen(infotxt)) - 1;

            if (len > 0) {
                // remove trailing commas and spaces
                while (infotxt[len] == ',' || infotxt[len] == ' ') {
                    infotxt[len--] = '\0';
                    if (len < 0) {
                        break;
                    }
                }

                fprintf(log_fd, "%s %s\n", logtimestamp, infotxt);
            }
            fclose(log_fd);
        }
        free(infotxt);
    }

    pthread_mutex_unlock(&write_log_mutex);
}

/* Appends text to the log buffer and mirrors it into the parallel style
   buffer ('A' = normal, 'B' = clickable blue underlined path). */
static void info_append(const char *text, char style)
{
    fl_g->info_buffer->append(text);
    size_t len = strlen(text);
    if (len > 0) {
        char *fill = (char *)malloc(len + 1);
        if (fill != NULL) {
            memset(fill, style, len);
            fill[len] = '\0';
            fl_g->info_style_buffer->append(fill);
            free(fill);
        }
    }
}

/* Minute stamp, shared by print_info and print_info_path. */
static void info_minute_stamp(struct tm *current_localtime)
{
    static struct tm previous_localtime;
    char timebuf[16];
    if ((previous_localtime.tm_min != current_localtime->tm_min) ||
        (previous_localtime.tm_hour != current_localtime->tm_hour)) {
        previous_localtime.tm_min = current_localtime->tm_min;
        previous_localtime.tm_hour = current_localtime->tm_hour;
        strftime(timebuf, sizeof(timebuf), "\n%H:%M:", current_localtime);
        info_append(timebuf, 'A');
    }
}

static void info_scroll_to_end(void)
{
    fl_g->info_output->insert_position(fl_g->info_buffer->length());
    fl_g->info_output->show_insert_position();
    fl_g->info_output->redraw();
}

/* Prints "<label>: <path>" as one log line; the path is styled as a blue
   underlined link. On Windows the displayed path is normalized to
   backslashes. A click on such a line opens the file manager (folder only,
   never the file itself - see fl_info_display.h). */
void print_info_path(const char *label, const char *path)
{
    if (cfg.main.disable_log) {
        return;
    }
    if (path == NULL || path[0] == '\0') {
        return;
    }
    char disp[2048];
    snprintf(disp, sizeof(disp), "%s", path);
#ifdef _WIN32
    for (char *p = disp; *p != '\0'; p++) {
        if (*p == '/') {
            *p = '\\';
        }
    }
#endif
    char label_line[64];
    snprintf(label_line, sizeof(label_line), "%s: ", label);
    time_t current_time = time(NULL);
    struct tm *current_localtime = localtime(&current_time);
    Fl::lock();
    info_minute_stamp(current_localtime);
    info_append("\n", 'A');
    info_append(label_line, 'A');
    info_append(disp, 'B');
    info_scroll_to_end();
    Fl::unlock();
}

/* Startup block: where the configuration, the log file and the recording
   folder live - all clickable. */
void print_startup_paths(const char *cfg_path)
{
    print_info_path("Config file", cfg_path);
    print_info_path("Log file", cfg.main.log_file);
    print_info_path("Recording folder", cfg.rec.folder);
}

void print_recording_path(const char *path)
{
    print_info_path("Recording to", path);
}

void print_info(const char *info, int info_type)
{
    if (cfg.main.disable_log) {
        return;
    }

    time_t current_time;
    struct tm *current_localtime;

    current_time = time(NULL);
    current_localtime = localtime(&current_time);

    Fl::lock();

    info_minute_stamp(current_localtime);
    info_append("\n", 'A');
    info_append(info, 'A');

    // always scroll to the last line
    info_scroll_to_end();

    Fl::unlock();

    // log to log_file if defined
    /* if ((cfg.main.log_file != NULL) && (strlen(cfg.main.log_file) > 0)) {
     log_fd = fl_fopen(cfg.main.log_file, "ab");
     if (log_fd != NULL) {
         strftime(logtimestamp, sizeof(logtimestamp), "%Y-%m-%d %H:%M:%S", current_localtime);
         if (strchr(infotxt, ':')) {
             strrpl(&infotxt, (char *)"\n", (char *)", ", MODE_ALL);
         }
         else {
             strrpl(&infotxt, (char *)"\n", (char *)" ", MODE_ALL);
         }

         strrpl(&infotxt, (char *)":,", (char *)": ", MODE_ALL);
         strrpl(&infotxt, (char *)"\t", (char *)"", MODE_ALL);

         len = int(strlen(infotxt)) - 1;

         if (len > 0) {
             // remove trailing commas and spaces
             while (infotxt[len] == ',' || infotxt[len] == ' ') {
                 infotxt[len--] = '\0';
                 if (len < 0) {
                     break;
                 }
             }

             fprintf(log_fd, "%s %s\n", logtimestamp, infotxt);
         }
         fclose(log_fd);
     }
    }*/

    write_log(info);
}

void print_lcd(const char *text, int len, int home, int clear)
{
    lcd_is_idle = (strcmp(text, _("idle")) == 0) ? 1 : 0;
    if (lcd_is_idle && !cfg.gui.option04) {
        fl_g->sponsor_logo->show();
    }
    else {
        fl_g->sponsor_logo->hide();
    }

    if (clear) {
        fl_g->lcd->clear();
    }

    fl_g->lcd->print((const uchar *)text, len);

    if (home) {
        fl_g->lcd->cursor_pos(0);
    }
}

int eval_record_path(int use_previous_index)
{
    int ret;
    int has_index_var = 0;
    char *expanded_rec_folder;
    char *expanded_filename;
    char i_str[12];
    static uint32_t previous_index = 0;

    expanded_rec_folder = (char *)malloc(PATH_MAX * sizeof(char));

    // Check and replace placeholders in record folder

    // expand environment vars like ~, $HOME and %LOCALAPPDATA%
    fl_filename_expand(expanded_rec_folder, PATH_MAX, cfg.rec.folder);

    // Using %i in record folder is not allowed
    strrpl(&expanded_rec_folder, (char *)"%i", (char *)"", MODE_ALL);

    // expand fmt variables like record_folder_%d_%m_%y to record_folder_05_11_2014
    ret = expand_string(&expanded_rec_folder);
    if (ret == 0) {
        fl_alert(_("Could not create recording folder:\n%s\nPlease make sure the folder contains only valid format specifiers."), cfg.rec.folder);
        free(expanded_rec_folder);
        return 1;
    }

    // Replace %N with current server name if available
    if (cfg.main.num_of_srv > 0) {
        strrpl(&expanded_rec_folder, (char *)"%N", cfg.srv[cfg.selected_srv]->name, MODE_ALL);
    }
    else {
        strrpl(&expanded_rec_folder, (char *)"%N", (char *)"", MODE_ALL);
    }

    // Create recording directory if it does not exist yet
    if (util_mkpath(expanded_rec_folder) != 0) {
        fl_alert(_("Could not create recording folder %s\n"), expanded_rec_folder);
        free(expanded_rec_folder);
        return 1;
    }

    // Check and replace placeholders in record file name
    expanded_filename = strdup(cfg.rec.filename);
    ret = expand_string(&expanded_filename);
    if (ret == 0) {
        fl_alert(_("Could not create recording file:\n%s\nPlease make sure the filename contains only valid format specifiers."), cfg.rec.filename);
        free(expanded_filename);
        free(expanded_rec_folder);
        return 1;
    }

    // Replace %N with current server name if available
    if (cfg.main.num_of_srv > 0) {
        strrpl(&expanded_filename, (char *)"%N", cfg.srv[cfg.selected_srv]->name, MODE_ALL);
    }
    else {
        strrpl(&expanded_filename, (char *)"%N", (char *)"", MODE_ALL);
    }

    // check if there is an index variable in the filename
    if (strstr(cfg.rec.filename, "%i")) {
        has_index_var = 1;
    }

    cfg.rec.path = (char *)realloc(cfg.rec.path, (strlen(expanded_rec_folder) + strlen(expanded_filename) + 1) * sizeof(char));

    strcpy(cfg.rec.path, expanded_rec_folder);
    strcat(cfg.rec.path, expanded_filename);

    if (use_previous_index == 1) {
        snprintf(i_str, sizeof(i_str), "%d", previous_index);
        strrpl(&cfg.rec.path, (char *)"%i", i_str, MODE_ALL);
    }
    else {
        strrpl(&cfg.rec.path, (char *)"%i", (char *)"1", MODE_ALL);
        previous_index = 1;

        if (fl_access(cfg.rec.path, F_OK) == 0) {
            if (has_index_var == 1) {
                for (uint32_t i = 2; /*inf*/; i++) {
                    strcpy(cfg.rec.path, expanded_rec_folder);
                    strcat(cfg.rec.path, expanded_filename);
                    snprintf(i_str, sizeof(i_str), "%d", i);
                    strrpl(&cfg.rec.path, (char *)"%i", i_str, MODE_ALL);

                    if (fl_access(cfg.rec.path, F_OK) < 0) {
                        previous_index = i;
                        break;
                    }

                    if (i == 0xFFFFFFFF) { // 2^32-1
                        fl_alert(_("Could not find a valid filename"));
                        free(expanded_filename);
                        free(expanded_rec_folder);
                        return 1;
                    }
                }
            }
        }
    }

    free(expanded_filename);
    free(expanded_rec_folder);

    return 0;
}

int expand_string(char **str)
{
    int str_len;
    char expanded_str[1024];
    struct tm *date;
    const time_t t = time(NULL);

    // The %i (index number) place holder must be replaced with %%i
    // Otherwise strftime will replace %i with i and the index number will loose its function
    strrpl(str, (char *)"%i", (char *)"%%i", MODE_ALL);

    // Above statement applies also to %N
    strrpl(str, (char *)"%N", (char *)"%%N", MODE_ALL);

    // %c, %x, %X specifiers are not allowed because they return illegal characters for file names
    // Therefore we make sure that strftime will ignore them
    strrpl(str, (char *)"%c", (char *)"%%c", MODE_ALL);
    strrpl(str, (char *)"%x", (char *)"%%x", MODE_ALL);
    strrpl(str, (char *)"%X", (char *)"%%X", MODE_ALL);

    date = localtime(&t);
    strftime(expanded_str, sizeof(expanded_str) - 1, *str, date);

    str_len = strlen(expanded_str);
    *str = (char *)realloc(*str, str_len + 1);
    strncpy(*str, expanded_str, str_len + 1);
    return str_len;
}

void test_file_extension(void)
{
    char *current_ext;
    char *new_ext = cfg.rec.codec;

    if (!strcmp(cfg.rec.codec, "mp3")) {
        if (cfg.mp3_codec_rec.container == 1) new_ext = (char *)"wav";
        else if (cfg.mp3_codec_rec.container == 2) new_ext = (char *)"m4a";
        else if (cfg.mp3_codec_rec.container == 3) new_ext = (char *)"mka";
    }
    else if (!strcmp(cfg.rec.codec, "aac")) {
        if (cfg.aac_codec_rec.container == 1) {
            new_ext = (char *)"m4a";
        }
        else if (cfg.aac_codec_rec.container == 2) {
            new_ext = (char *)"mka";
        }
        else {
            /* xHE-AAC raw output is LATM/LOAS framed, not ADTS. */
            new_ext = (char *)(aac_profile_is_xhe(cfg.aac_codec_rec.profile) ? "loas" : "aac");
        }
    }
    else if (!strcmp(cfg.rec.codec, "ogg")) {
        if (cfg.vorbis_codec_rec.container == 1) {
            new_ext = (char *)"webm";
        }
        else if (cfg.vorbis_codec_rec.container == 2) {
            new_ext = (char *)"mka";
        }
        else {
            new_ext = (char *)(cfg.vorbis_codec_rec.ogg_ext ? "oga" : "ogg");
        }
    }
    else if (!strcmp(cfg.rec.codec, "opus")) {
        if (cfg.opus_codec_rec.container == 1) new_ext = (char *)"m4a";
        else if (cfg.opus_codec_rec.container == 2) new_ext = (char *)"webm";
        else if (cfg.opus_codec_rec.container == 3) new_ext = (char *)"mka";
    }
    else if (!strcmp(cfg.rec.codec, "flac")) {
        if (cfg.flac_codec_rec.container == 1) new_ext = (char *)"m4a";
        else if (cfg.flac_codec_rec.container == 2) new_ext = (char *)"mka";
        else new_ext = (char *)"flac";
    }
    else if (!strcmp(cfg.rec.codec, "wav")) {
        if (cfg.wav_codec_rec.container == 1 && rec_wav_fmp4_supported()) new_ext = (char *)"m4a";
        else if (cfg.wav_codec_rec.container == 2) new_ext = (char *)"mka";
        else new_ext = (char *)"wav";
    }

    current_ext = util_get_file_extension(cfg.rec.filename);

    // Append extension
    if (current_ext == NULL) {
        cfg.rec.filename = (char *)realloc(cfg.rec.filename, strlen(cfg.rec.filename) + strlen(new_ext) + 2);
        strcat(cfg.rec.filename, ".");
        strcat(cfg.rec.filename, new_ext);
        fl_g->input_rec_filename->value(cfg.rec.filename);
    }
    // Replace extension
    else if (strcmp(current_ext, new_ext)) {
        strrpl(&cfg.rec.filename, current_ext, new_ext, MODE_LAST);
        fl_g->input_rec_filename->value(cfg.rec.filename);
    }
}

/* Selects the live container from the configured streaming protocols:
   Opus/FLAC switch to fMP4/CMAF whenever HLS or DASH is enabled, Vorbis
   switches to WebM when HLS or DASH is selected (classic Ogg and WebM are
   mutually exclusive). */
void sync_stream_container_from_cfg(void)
{
    /* The classic streams always keep their native classic containers (Opus
       Ogg, Vorbis Ogg, FLAC Ogg, legacy AAC ADTS).  HLS/DASH containers are
       derived by the Icecast remuxer from that classic stream, so protocol
       or container changes never alter the classic output. */
    opus_stream.fmp4 = (cfg.opus_codec_stream.classic_container == 1) ? 1 : 0;
    opus_stream.webm = (cfg.opus_codec_stream.classic_container == 2) ? 1 : 0;
    vorbis_stream.webm_mode = cfg.vorbis_codec_stream.classic_webm ? 1 : 0;
    flac_stream.fmp4 = cfg.flac_codec_stream.classic_fmp4 ? 1 : 0;
    opus_rec.fmp4 = (cfg.opus_codec_rec.container == 1) ? 1 : 0;
    opus_rec.webm = (cfg.opus_codec_rec.container == 2 || cfg.opus_codec_rec.container == 3) ? 1 : 0;
    opus_rec.webm_mkv = (cfg.opus_codec_rec.container == 3) ? 1 : 0;
    vorbis_rec.webm_mode = (cfg.vorbis_codec_rec.container == 1 || cfg.vorbis_codec_rec.container == 2) ? 1 : 0;
    vorbis_rec.webm_mkv = (cfg.vorbis_codec_rec.container == 2) ? 1 : 0;
    flac_rec.fmp4 = (cfg.flac_codec_rec.container == 1) ? 1 : 0;
    flac_rec.mkv = (cfg.flac_codec_rec.container == 2) ? 1 : 0;
    lame_rec.no_vbr_tag = (cfg.mp3_codec_rec.container != 0) ? 1 : 0;
    cfg.rec.mp4_container = (cfg.aac_codec_rec.container == 1) ? 1 : 0;
}

void update_codec_samplerates(void)
{
    resampler_sanitize_dir(0, 0);
    resampler_sanitize_dir(1, 0);
    int stream_sr = snd_get_stream_samplerate();
    int rec_sr = snd_get_rec_samplerate();
    int sl = stream_ui_locked() ? 1 : 0;
    int rl = recording ? 1 : 0;

    sync_stream_container_from_cfg();
    refresh_mp3_vbr_limits();
    if (fl_g != NULL && fl_g->choice_cfg_codec != NULL && codec_ui_to_cfg(fl_g->choice_cfg_codec->value()) == CHOICE_MP3 &&
        fl_g->choice_cfg_bitrate != NULL) {
        update_stream_bitrate_list(CHOICE_MP3);
    }
    if (fl_g != NULL && fl_g->choice_rec_codec != NULL && codec_ui_to_cfg(fl_g->choice_rec_codec->value()) == CHOICE_MP3 &&
        fl_g->choice_rec_bitrate != NULL) {
        update_rec_bitrate_list(CHOICE_MP3);
    }

    /* Never touch or reinitialise an encoder that is currently used by the
       live streaming or recording thread. Streaming and recording are
       independent directions: changing recording settings while streaming
       must not reset the stream encoder (and vice versa). */
    if (!sl) {
        lame_stream.samplerate_in = stream_sr;
        lame_stream.samplerate_out = cfg.mp3_codec_stream.resampling_freq > 0 ? cfg.mp3_codec_stream.resampling_freq : stream_sr;
        lame_enc_reinit(&lame_stream);

        vorbis_stream.channel = cfg.audio.channel;
        vorbis_stream.bitrate = cfg.audio.bitrate;
        vorbis_stream.bitrate_mode = cfg.vorbis_codec_stream.bitrate_mode;
        vorbis_stream.vbr_quality = cfg.vorbis_codec_stream.vbr_quality;
        vorbis_stream.vbr_min_bitrate = cfg.vorbis_codec_stream.vbr_min_bitrate;
        vorbis_stream.vbr_max_bitrate = cfg.vorbis_codec_stream.vbr_max_bitrate;
        vorbis_stream.samplerate = stream_sr;
        vorbis_enc_reinit(&vorbis_stream);
        commit_vorbis_from_enc(&vorbis_stream, 0);

        opus_stream.samplerate = stream_sr;
        opus_enc_reinit(&opus_stream);

#ifdef HAVE_LIBFDK_AAC
        if (g_aac_lib_available == 1 || g_xhe_lib_available == 1) {
            sync_aac_stream_from_cfg();
            aac_enc_reinit(&aac_stream);
        }
#endif

        flac_stream.samplerate = stream_sr;
        flac_stream.compression = cfg.flac_codec_stream.compression;
        flac_enc_reinit(&flac_stream);
    }

    if (!rl) {
        lame_rec.samplerate_in = rec_sr;
        lame_rec.samplerate_out = cfg.mp3_codec_rec.resampling_freq > 0 ? cfg.mp3_codec_rec.resampling_freq : rec_sr;
        lame_enc_reinit(&lame_rec);

        vorbis_rec.channel = cfg.audio.channel;
        vorbis_rec.bitrate = cfg.rec.bitrate;
        vorbis_rec.bitrate_mode = cfg.vorbis_codec_rec.bitrate_mode;
        vorbis_rec.vbr_quality = cfg.vorbis_codec_rec.vbr_quality;
        vorbis_rec.vbr_min_bitrate = cfg.vorbis_codec_rec.vbr_min_bitrate;
        vorbis_rec.vbr_max_bitrate = cfg.vorbis_codec_rec.vbr_max_bitrate;
        vorbis_rec.samplerate = rec_sr;
        vorbis_enc_reinit(&vorbis_rec);
        commit_vorbis_from_enc(&vorbis_rec, 1);

        opus_rec.samplerate = rec_sr;
        opus_enc_reinit(&opus_rec);

#ifdef HAVE_LIBFDK_AAC
        if (g_aac_lib_available == 1 || g_xhe_lib_available == 1) {
            sync_aac_rec_from_cfg();
            aac_enc_reinit(&aac_rec);
        }
#endif

        flac_rec.samplerate = rec_sr;
        flac_rec.compression = cfg.flac_codec_rec.compression;
        flac_enc_reinit(&flac_rec);
    }
}

void window_outer_frame_offset(Fl_Window *win, int *dx, int *dy)
{
    if (dx != NULL) *dx = 0;
    if (dy != NULL) *dy = 0;
#ifdef WIN32
    if (win == NULL || dx == NULL || dy == NULL) return;
    HWND hwnd = fl_xid(win);
    if (hwnd == NULL) return;
    LONG style = GetWindowLongA(hwnd, GWL_STYLE);
    LONG exstyle = GetWindowLongA(hwnd, GWL_EXSTYLE);
    RECT r = { 0, 0, 0, 0 };
    if (!AdjustWindowRectEx(&r, style, FALSE, exstyle)) return;
    int screen = Fl::screen_num(win->x(), win->y());
    float scale = Fl::screen_scale(screen);
    if (scale <= 0.0f) scale = 1.0f;
    *dx = (int)floor((double)(-r.left) / (double)scale + 0.5);
    *dy = (int)floor((double)(-r.top) / (double)scale + 0.5);
#else
    (void)win;
#endif
}

void init_main_gui_and_audio(void)
{
    int sx, sy, sw, sh;
    int butt_x, butt_y, butt_w, butt_h;
    int current_screen;

    init_backlog_gui();
    backlog_apply_3d_buttons(fl_g->window_cfg);
    backlog_apply_3d_buttons(fl_g->window_stream_codec_settings);
    backlog_apply_3d_buttons(fl_g->window_rec_codec_settings);
    backlog_apply_3d_buttons(fl_g->window_mixer);

    static bool wheel_handler_added = false;
    if (!wheel_handler_added) {
        Fl::add_handler(choice_mousewheel_handler);
        wheel_handler_added = true;
    }

    butt_w = fl_g->window_main->w();
    butt_h = fl_g->window_main->h();
    int frame_x = 0, frame_y = 0;
    window_outer_frame_offset(fl_g->window_main, &frame_x, &frame_y);

    Fl::screen_xywh(sx, sy, sw, sh);
    current_screen = Fl::screen_num(sx, sy);

    // Make sure butt is opened at screen center on first start
    if (cfg.gui.x_pos == -1 && cfg.gui.y_pos == -1) {
        Fl::screen_xywh(sx, sy, sw, sh, current_screen);
        cfg.gui.x_pos = sx + sw / 2 - butt_w / 2 - frame_x;
        cfg.gui.y_pos = sy + sh / 2 - butt_h / 2 - frame_y;
    }

    if (cfg.gui.remember_pos) {
        butt_x = cfg.gui.x_pos;
        butt_y = cfg.gui.y_pos;

        int is_visible = 0;
        for (int i = 0; i < Fl::screen_count(); i++) {
            Fl::screen_xywh(sx, sy, sw, sh, i);
            if ((butt_x >= sx - butt_w + 50) && (butt_x + 50 < (sx + sw)) && (butt_y >= sy - butt_h + 50) && (butt_y + 50 < (sy + sh))) {
                is_visible = 1;
            }
        }

        // Move butt window to the saved position only if at least 50 pixel of butt are visible on the screen
        if (is_visible) {
            fl_g->window_main->position(cfg.gui.x_pos + frame_x, cfg.gui.y_pos + frame_y);
        }

        if (cfg.gui.window_height > 213) {
            int target_h = cfg.gui.window_height;
            int wsx = 0, wsy = 0, wsw = 0, wsh = 0;
            Fl::screen_work_area(wsx, wsy, wsw, wsh, Fl::screen_num(fl_g->window_main->x(), fl_g->window_main->y()));
            if (wsh > 100 && target_h > wsh - 20) target_h = wsh - 20;
            fl_g->window_main->resize(fl_g->window_main->x(), fl_g->window_main->y(),
                                      fl_g->window_main->w() < 430 ? 430 : fl_g->window_main->w(), target_h);
        }
        // Keep at least part of the restored window inside the visible work area.
        {
            int wsx = 0, wsy = 0, wsw = 0, wsh = 0;
            Fl::screen_work_area(wsx, wsy, wsw, wsh, Fl::screen_num(fl_g->window_main->x(), fl_g->window_main->y()));
            int wx = fl_g->window_main->x() - frame_x, wy = fl_g->window_main->y() - frame_y;
            if (wx + 50 > wsx + wsw) wx = wsx + wsw - 50;
            if (wy + 50 > wsy + wsh) wy = wsy + wsh - 50;
            if (wx < wsx - fl_g->window_main->w() + 50) wx = wsx;
            if (wy < wsy) wy = wsy;
            fl_g->window_main->position(wx + frame_x, wy + frame_y);
        }
    }
    else { // Open at screen center if cfg.gui.remember_pos == 0
        Fl::screen_xywh(sx, sy, sw, sh, current_screen);
        fl_g->window_main->position(sx + sw / 2 - butt_w / 2 + frame_x, sy + sh / 2 - butt_h / 2 + frame_y);
    }

    fl_g->slider_gain->value(util_factor_to_db(cfg.main.gain));
    fl_g->slider_gain->do_callback();

    if (cfg.gui.ontop) {
        fl_g->window_main->stay_on_top(1);
    }

    fl_g->button_info->label(_("Hide log"));
    if (Fl_Toggle_3D_Button *tb = dynamic_cast<Fl_Toggle_3D_Button *>(fl_g->button_info)) tb->set_pressed(false);
    if (cfg.gui.hide_log_window) {
        button_info_cb();
    }

    sync_stream_container_from_cfg();
    lame_stream.channel = cfg.audio.channel;
    lame_stream.bitrate = cfg.audio.bitrate;
    lame_stream.samplerate_in = snd_get_stream_samplerate();
    lame_stream.enc_quality = cfg.mp3_codec_stream.enc_quality;
    lame_stream.stereo_mode = cfg.mp3_codec_stream.stereo_mode;
    lame_stream.bitrate_mode = cfg.mp3_codec_stream.bitrate_mode;
    lame_stream.vbr_quality = cfg.mp3_codec_stream.vbr_quality;
    lame_stream.vbr_old = cfg.mp3_codec_stream.vbr_old;
    lame_stream.vbr_min_bitrate = cfg.mp3_codec_stream.vbr_min_bitrate;
    lame_stream.vbr_max_bitrate = cfg.mp3_codec_stream.vbr_max_bitrate;
    lame_stream.vbr_force_min_bitrate = cfg.mp3_codec_stream.vbr_force_min_bitrate;
    lame_stream.lowpass_freq = cfg.mp3_codec_stream.lowpass_freq * cfg.mp3_codec_stream.lowpass_freq_active;
    lame_stream.lowpass_width = cfg.mp3_codec_stream.lowpass_width * cfg.mp3_codec_stream.lowpass_width_active;
    lame_stream.highpass_freq = cfg.mp3_codec_stream.highpass_freq * cfg.mp3_codec_stream.highpass_freq_active;
    lame_stream.highpass_width = cfg.mp3_codec_stream.highpass_width * cfg.mp3_codec_stream.highpass_width_active;
    lame_stream.samplerate_out = cfg.mp3_codec_stream.resampling_freq > 0 ? cfg.mp3_codec_stream.resampling_freq : lame_stream.samplerate_in;
    lame_enc_reinit(&lame_stream);

    lame_rec.channel = cfg.audio.channel;
    lame_rec.bitrate = cfg.rec.bitrate;
    lame_rec.samplerate_in = snd_get_rec_samplerate();
    lame_rec.enc_quality = cfg.mp3_codec_rec.enc_quality;
    lame_rec.stereo_mode = cfg.mp3_codec_rec.stereo_mode;
    lame_rec.bitrate_mode = cfg.mp3_codec_rec.bitrate_mode;
    lame_rec.vbr_quality = cfg.mp3_codec_rec.vbr_quality;
    lame_rec.vbr_old = cfg.mp3_codec_rec.vbr_old;
    lame_rec.vbr_min_bitrate = cfg.mp3_codec_rec.vbr_min_bitrate;
    lame_rec.vbr_max_bitrate = cfg.mp3_codec_rec.vbr_max_bitrate;
    lame_rec.vbr_force_min_bitrate = cfg.mp3_codec_rec.vbr_force_min_bitrate;
    lame_rec.lowpass_freq = cfg.mp3_codec_rec.lowpass_freq * cfg.mp3_codec_rec.lowpass_freq_active;
    lame_rec.lowpass_width = cfg.mp3_codec_rec.lowpass_width * cfg.mp3_codec_rec.lowpass_width_active;
    lame_rec.highpass_freq = cfg.mp3_codec_rec.highpass_freq * cfg.mp3_codec_rec.highpass_freq_active;
    lame_rec.highpass_width = cfg.mp3_codec_rec.highpass_width * cfg.mp3_codec_rec.highpass_width_active;
    lame_rec.samplerate_out = cfg.mp3_codec_rec.resampling_freq > 0 ? cfg.mp3_codec_rec.resampling_freq : lame_rec.samplerate_in;
    lame_enc_reinit(&lame_rec);

    vorbis_stream.channel = cfg.audio.channel;
    vorbis_stream.bitrate = cfg.audio.bitrate;
    vorbis_stream.samplerate = snd_get_stream_samplerate();
    vorbis_stream.bitrate_mode = cfg.vorbis_codec_stream.bitrate_mode;
    vorbis_stream.vbr_quality = cfg.vorbis_codec_stream.vbr_quality;
    vorbis_stream.vbr_min_bitrate = cfg.vorbis_codec_stream.vbr_min_bitrate;
    vorbis_stream.vbr_max_bitrate = cfg.vorbis_codec_stream.vbr_max_bitrate;
    vorbis_enc_reinit(&vorbis_stream);
    commit_vorbis_from_enc(&vorbis_stream, 0);

    vorbis_rec.channel = cfg.audio.channel;
    vorbis_rec.bitrate = cfg.rec.bitrate;
    vorbis_rec.samplerate = snd_get_rec_samplerate();
    vorbis_rec.bitrate_mode = cfg.vorbis_codec_rec.bitrate_mode;
    vorbis_rec.vbr_quality = cfg.vorbis_codec_rec.vbr_quality;
    vorbis_rec.vbr_min_bitrate = cfg.vorbis_codec_rec.vbr_min_bitrate;
    vorbis_rec.vbr_max_bitrate = cfg.vorbis_codec_rec.vbr_max_bitrate;
    vorbis_enc_reinit(&vorbis_rec);
    commit_vorbis_from_enc(&vorbis_rec, 1);

    opus_stream.channel = cfg.audio.channel;
    opus_stream.bitrate = cfg.audio.bitrate * 1000;
    opus_stream.samplerate = snd_get_stream_samplerate();
    opus_stream.bitrate_mode = cfg.opus_codec_stream.bitrate_mode;
    opus_stream.audio_type = cfg.opus_codec_stream.audio_type;
    opus_stream.quality = cfg.opus_codec_stream.quality;
    opus_stream.bandwidth = cfg.opus_codec_stream.bandwidth;
    opus_enc_alloc(&opus_stream);
    opus_enc_init(&opus_stream);

    opus_rec.channel = cfg.audio.channel;
    opus_rec.bitrate = cfg.rec.bitrate * 1000;
    opus_rec.samplerate = snd_get_rec_samplerate();
    opus_rec.bitrate_mode = cfg.opus_codec_rec.bitrate_mode;
    opus_rec.audio_type = cfg.opus_codec_rec.audio_type;
    opus_rec.quality = cfg.opus_codec_rec.quality;
    opus_rec.bandwidth = cfg.opus_codec_rec.bandwidth;
    opus_enc_alloc(&opus_rec);
    opus_enc_init(&opus_rec);

#ifdef HAVE_LIBFDK_AAC
    if (g_aac_lib_available == 1 || g_xhe_lib_available == 1) {
        sync_aac_stream_from_cfg();
        aac_enc_reinit(&aac_stream);
        sync_aac_rec_from_cfg();
        aac_enc_reinit(&aac_rec);
    }
#endif

    flac_stream.channel = cfg.audio.channel;
    flac_stream.samplerate = snd_get_stream_samplerate();
    flac_stream.enc_type = FLAC_ENC_TYPE_STREAM;
    flac_stream.bit_depth = cfg.flac_codec_stream.bit_depth;
    flac_stream.compression = cfg.flac_codec_stream.compression;
    flac_enc_reinit(&flac_stream);

    flac_rec.channel = cfg.audio.channel;
    flac_rec.samplerate = snd_get_rec_samplerate();
    flac_rec.enc_type = FLAC_ENC_TYPE_REC;
    flac_rec.bit_depth = cfg.flac_codec_rec.bit_depth;
    flac_rec.compression = cfg.flac_codec_rec.compression;
    flac_enc_reinit(&flac_rec);
}

char *ask_user_msg = NULL;
char *ask_user_hash = NULL;
int ask_user_has_clicked = 0;
int ask_user_answer = 0;

void ask_user_reset(void)
{
    if (ask_user_msg != NULL) {
        free(ask_user_msg);
        ask_user_msg = NULL;
    }
    if (ask_user_hash != NULL) {
        free(ask_user_hash);
        ask_user_hash = NULL;
    }
    ask_user_has_clicked = 0;
}

int ask_user_get_has_clicked(void)
{
    return ask_user_has_clicked;
}

int ask_user_get_answer(void)
{
    return ask_user_answer;
}

void ask_user_set_msg(char *msg)
{
    int len = strlen(msg);
    ask_user_msg = (char *)calloc(len + 1, sizeof(char));
    strncpy(ask_user_msg, msg, len);
}

void ask_user_set_hash(char *hash)
{
    int len = strlen(hash);
    ask_user_hash = (char *)calloc(len + 1, sizeof(char));
    strncpy(ask_user_hash, hash, len);
}

void ask_user_ask(void)
{
    if (fl_choice("%s", _("TRUST"), _("No"), NULL, ask_user_msg) == 1) { // No
        ask_user_answer = IC_ABORT;
    }
    else { // TRUST
        int len = strlen(ask_user_hash);
        cfg.srv[cfg.selected_srv]->cert_hash = (char *)realloc(cfg.srv[cfg.selected_srv]->cert_hash, len + 1);

        memset(cfg.srv[cfg.selected_srv]->cert_hash, 0, len + 1);
        strncpy(cfg.srv[cfg.selected_srv]->cert_hash, ask_user_hash, len);
        ask_user_answer = IC_RETRY;
    }

    ask_user_has_clicked = 1;
}

static void backlog_set_input_choice_enabled(Fl_Input_Choice *ch, int enabled)
{
    if (ch == NULL) return;
    if (enabled) {
        ch->activate();
        if (ch->input()) ch->input()->activate();
    }
    else {
        ch->deactivate();
        if (ch->input()) ch->input()->deactivate();
    }
    ch->redraw();
}

/* Applies the lock state to the shared lowpass/channel controls and the
   per-direction resampler controls in both codec windows, the optional
   Audio-tab resampler widgets and the global DSP tab.  While streaming or
   recording, every live setting is read-only. */
static void sync_audio_filter_locks(void)
{
    if (fl_g == NULL) return;
    int sl = stream_ui_locked() ? 1 : 0;
    int rl = recording ? 1 : 0;
    int shared = (sl || rl) ? 1 : 0;
    int lp_on = cfg.dsp.lowpass_active ? 1 : 0;
    for (int i = 0; i < 6; i++) {
        CodecFilterWidgets &fs = fl_g->filter_stream[i];
        if (fs.check_lowpass != NULL) {
            if (shared) fs.check_lowpass->deactivate(); else fs.check_lowpass->activate();
            fs.check_lowpass->redraw();
        }
        backlog_set_input_choice_enabled(fs.choice_lowpass, (!shared && lp_on) ? 1 : 0);
        if (fs.check_resampler != NULL) {
            if (sl) fs.check_resampler->deactivate(); else fs.check_resampler->activate();
            fs.check_resampler->redraw();
        }
        backlog_set_input_choice_enabled(fs.choice_resampler, (!sl && cfg.audio.resampler_active) ? 1 : 0);
        if (fs.choice_channel != NULL) {
            if (shared) fs.choice_channel->deactivate(); else fs.choice_channel->activate();
            fs.choice_channel->redraw();
        }

        CodecFilterWidgets &fr = fl_g->filter_rec[i];
        if (fr.check_lowpass != NULL) {
            if (shared) fr.check_lowpass->deactivate(); else fr.check_lowpass->activate();
            fr.check_lowpass->redraw();
        }
        backlog_set_input_choice_enabled(fr.choice_lowpass, (!shared && lp_on) ? 1 : 0);
        if (fr.check_resampler != NULL) {
            if (rl) fr.check_resampler->deactivate(); else fr.check_resampler->activate();
            fr.check_resampler->redraw();
        }
        backlog_set_input_choice_enabled(fr.choice_resampler, (!rl && cfg.audio.resampler_active_rec) ? 1 : 0);
        if (fr.choice_channel != NULL) {
            if (shared) fr.choice_channel->deactivate(); else fr.choice_channel->activate();
            fr.choice_channel->redraw();
        }
    }
    if (fl_g->check_cfg_resampler_stream != NULL) {
        if (sl) fl_g->check_cfg_resampler_stream->deactivate(); else fl_g->check_cfg_resampler_stream->activate();
        fl_g->check_cfg_resampler_stream->redraw();
    }
    backlog_set_input_choice_enabled(fl_g->choice_cfg_resampler_stream, (!sl && cfg.audio.resampler_active) ? 1 : 0);
    if (fl_g->check_cfg_resampler_rec != NULL) {
        if (rl) fl_g->check_cfg_resampler_rec->deactivate(); else fl_g->check_cfg_resampler_rec->activate();
        fl_g->check_cfg_resampler_rec->redraw();
    }
    backlog_set_input_choice_enabled(fl_g->choice_cfg_resampler_rec, (!rl && cfg.audio.resampler_active_rec) ? 1 : 0);

    /* EQ and DRC stay live adjustable during streaming/recording; only the
       costly global lowpass filter is locked while audio is processed. */
    if (fl_g->check_dsp_lowpass_enable != NULL) {
        if (shared) fl_g->check_dsp_lowpass_enable->deactivate(); else fl_g->check_dsp_lowpass_enable->activate();
        fl_g->check_dsp_lowpass_enable->redraw();
    }
    backlog_set_input_choice_enabled(fl_g->choice_dsp_lowpass, (!shared && lp_on) ? 1 : 0);
}

/* Streaming protocol checkboxes are only editable while no stream is active
   (or being connected).  This prevents protocol/container changes from
   racing with the live streaming thread and avoids invalid live states. */
static void backlog_set_protocol_widgets_active(bool active)
{
    Fl_Widget *ws[] = {
        (Fl_Widget *)fl_g->check_stream_mp3_classic,
        (Fl_Widget *)fl_g->check_stream_mp3_hls,
        (Fl_Widget *)fl_g->check_stream_mp3_dash,
        (Fl_Widget *)fl_g->check_stream_aac_classic,
        (Fl_Widget *)fl_g->check_stream_aac_hls,
        (Fl_Widget *)fl_g->check_stream_aac_dash,
        (Fl_Widget *)fl_g->check_stream_vorbis_classic,
        (Fl_Widget *)fl_g->check_stream_vorbis_hls,
        (Fl_Widget *)fl_g->check_stream_vorbis_dash,
        (Fl_Widget *)fl_g->check_stream_opus_classic,
        (Fl_Widget *)fl_g->check_stream_opus_hls,
        (Fl_Widget *)fl_g->check_stream_opus_dash,
        (Fl_Widget *)fl_g->check_stream_flac_classic,
        (Fl_Widget *)fl_g->check_stream_flac_hls,
        (Fl_Widget *)fl_g->check_stream_flac_dash,
        (Fl_Widget *)fl_g->check_stream_wav_classic,
        (Fl_Widget *)fl_g->check_stream_wav_hls,
        (Fl_Widget *)fl_g->check_stream_wav_dash
    };
    for (size_t i = 0; i < sizeof(ws) / sizeof(ws[0]); i++) {
        if (ws[i] != NULL) {
            if (active) ws[i]->activate();
            else ws[i]->deactivate();
            ws[i]->redraw();
        }
    }
    (void)active;
    sync_stream_protocol_container_widgets();
    /* Re-apply the WAV HLS/DASH, endianness and lock state. */
    update_wav_streaming_gui();
}

/* Syncs the per-codec classic container controls and the Opus HLS/DASH
   container choice from cfg.  Disabled controls still show the stored
   selection (grey), never a stale value. */
void sync_stream_protocol_container_widgets(void)
{
    if (fl_g == NULL) return;
    int locked = stream_ui_locked() ? 1 : 0;
    int xhe = aac_profile_is_xhe(cfg.aac_codec_stream.profile);
    if (fl_g->check_stream_aac_mp4 != NULL) {
        fl_g->check_stream_aac_mp4->value(aac_stream_classic_fmp4_effective());
        fl_g->check_stream_aac_mp4->copy_label(gettext("Use fMP4"));
        if (!locked && !xhe) fl_g->check_stream_aac_mp4->activate();
        else fl_g->check_stream_aac_mp4->deactivate();
        fl_g->check_stream_aac_mp4->redraw();
    }
    if (fl_g->check_stream_vorbis_webm != NULL) {
        fl_g->check_stream_vorbis_webm->value(cfg.vorbis_codec_stream.classic_webm ? 1 : 0);
        if (!locked) fl_g->check_stream_vorbis_webm->activate();
        else fl_g->check_stream_vorbis_webm->deactivate();
        fl_g->check_stream_vorbis_webm->redraw();
    }
    if (fl_g->check_stream_flac_fmp4 != NULL) {
        fl_g->check_stream_flac_fmp4->value(cfg.flac_codec_stream.classic_fmp4 ? 1 : 0);
        if (!locked) fl_g->check_stream_flac_fmp4->activate();
        else fl_g->check_stream_flac_fmp4->deactivate();
        fl_g->check_stream_flac_fmp4->redraw();
    }
    if (fl_g->choice_stream_opus_classic_container != NULL) {
        int cc = cfg.opus_codec_stream.classic_container;
        if (cc < 0 || cc > 2) cc = 0;
        fl_g->choice_stream_opus_classic_container->value(cc);
        if (!locked) fl_g->choice_stream_opus_classic_container->activate();
        else fl_g->choice_stream_opus_classic_container->deactivate();
        fl_g->choice_stream_opus_classic_container->redraw();
    }
    int show_container = (cfg.opus_codec_stream.proto_hls || cfg.opus_codec_stream.proto_dash) ? 1 : 0;
    int opus_target_free = (cfg.opus_codec_stream.classic_container == 0);
    if (fl_g->choice_stream_opus_container != NULL) {
        fl_g->choice_stream_opus_container->value(cfg.opus_codec_stream.container ? 1 : 0);
        if (!locked && show_container && opus_target_free) fl_g->choice_stream_opus_container->activate();
        else fl_g->choice_stream_opus_container->deactivate();
        fl_g->choice_stream_opus_container->redraw();
    }
    if (fl_g->box_stream_opus_brace != NULL) {
        /* The grouping brace is always black, independent of the HLS/DASH
           checkbox state or stream lock. */
        fl_g->box_stream_opus_brace->labelcolor(FL_FOREGROUND_COLOR);
        fl_g->box_stream_opus_brace->redraw();
    }
    if (fl_g->check_stream_mp3_classic_fmp4 != NULL) {
        fl_g->check_stream_mp3_classic_fmp4->value(cfg.mp3_codec_stream.classic_fmp4 ? 1 : 0);
        if (!locked) fl_g->check_stream_mp3_classic_fmp4->activate();
        else fl_g->check_stream_mp3_classic_fmp4->deactivate();
        fl_g->check_stream_mp3_classic_fmp4->redraw();
    }
    if (fl_g->check_stream_mp3_hls_fmp4 != NULL) {
        int mp3_hls_fmp4 = (cfg.mp3_codec_stream.hls_fmp4 || cfg.mp3_codec_stream.classic_fmp4) ? 1 : 0;
        fl_g->check_stream_mp3_hls_fmp4->value(mp3_hls_fmp4);
        if (!locked && !cfg.mp3_codec_stream.classic_fmp4) fl_g->check_stream_mp3_hls_fmp4->activate();
        else fl_g->check_stream_mp3_hls_fmp4->deactivate();
        fl_g->check_stream_mp3_hls_fmp4->redraw();
    }
}

void activate_stream_ui_elements(void)
{
    if (!recording) {
        fl_g->choice_cfg_channel->activate();
        fl_g->choice_cfg_dev->activate();
        fl_g->choice_cfg_dev2->activate();
        fl_g->choice_cfg_samplerate->activate();
        if (fl_g->choice_cfg_left_channel != NULL) fl_g->choice_cfg_left_channel->activate();
        if (fl_g->choice_cfg_right_channel != NULL) fl_g->choice_cfg_right_channel->activate();
        if (fl_g->choice_cfg_left_channel2 != NULL) fl_g->choice_cfg_left_channel2->activate();
        if (fl_g->choice_cfg_right_channel2 != NULL) fl_g->choice_cfg_right_channel2->activate();
        fl_g->button_cfg_rescan_devices->activate();
        fl_g->button_cfg_import->activate();
    }

    fl_g->choice_cfg_codec->activate();
    fl_g->choice_cfg_bitrate->activate();

    fl_g->choice_stream_mp3_enc_quality->activate();
    fl_g->choice_stream_mp3_stereo_mode->activate();
    fl_g->choice_stream_mp3_vbr_quality->activate();
    fl_g->choice_stream_mp3_bitrate_mode->activate();
    fl_g->choice_stream_mp3_vbr_min_bitrate->activate();
    fl_g->choice_stream_mp3_vbr_max_bitrate->activate();
    fl_g->check_stream_mp3_force_min_bitrate->activate();
    if (fl_g->check_stream_mp3_vbr_old != NULL) fl_g->check_stream_mp3_vbr_old->activate();
    fl_g->choice_stream_mp3_resampling_freq->activate();
    fl_g->check_stream_mp3_activate_lowpass_freq->activate();
    fl_g->check_stream_mp3_activate_lowpass_width->activate();
    fl_g->check_stream_mp3_activate_highpass_freq->activate();
    fl_g->check_stream_mp3_activate_highpass_width->activate();
    if (fl_g->choice_stream_mp3_bitrate != NULL) fl_g->choice_stream_mp3_bitrate->activate();

    if (cfg.mp3_codec_stream.lowpass_freq_active == 1) {
        fl_g->input_stream_mp3_lowpass_freq->activate();
    }
    if (cfg.mp3_codec_stream.lowpass_width_active == 1) {
        fl_g->input_stream_mp3_lowpass_width->activate();
    }
    if (cfg.mp3_codec_stream.highpass_freq_active == 1) {
        fl_g->input_stream_mp3_highpass_freq->activate();
    }
    if (cfg.mp3_codec_stream.highpass_width_active == 1) {
        fl_g->input_stream_mp3_highpass_width->activate();
    }

    fl_g->choice_stream_vorbis_vbr_quality->activate();
    fl_g->choice_stream_vorbis_bitrate_mode->activate();
    fl_g->choice_stream_vorbis_vbr_min_bitrate->activate();
    fl_g->choice_stream_vorbis_vbr_max_bitrate->activate();
    if (fl_g->choice_stream_ogg_bitrate != NULL) fl_g->choice_stream_ogg_bitrate->activate();

    fl_g->choice_stream_opus_quality->activate();
    fl_g->choice_stream_opus_audio_type->activate();
    fl_g->choice_stream_opus_bandwidth->activate();
    fl_g->choice_stream_opus_bitrate_mode->activate();
    if (fl_g->choice_stream_opus_bitrate != NULL) fl_g->choice_stream_opus_bitrate->activate();

    fl_g->choice_stream_aac_profile->activate();
    fl_g->choice_stream_aac_afterburner->activate();
    fl_g->choice_stream_aac_bitrate_mode->activate();

    if (fl_g->choice_stream_aac_bitrate != NULL) fl_g->choice_stream_aac_bitrate->activate();
    if (fl_g->choice_stream_aac_vbr_level != NULL) fl_g->choice_stream_aac_vbr_level->activate();

    fl_g->radio_stream_flac_bit_depth_16->activate();
    fl_g->radio_stream_flac_bit_depth_24->activate();

    if (fl_g->choice_stream_wav_codec != NULL) fl_g->choice_stream_wav_codec->activate();
    if (fl_g->radio_stream_wav_bit_depth_16 != NULL) {
        if (cfg.wav_codec_stream.codec == 0) {
            fl_g->radio_stream_wav_bit_depth_u8->activate();
            fl_g->radio_stream_wav_bit_depth_16->activate();
            fl_g->radio_stream_wav_bit_depth_24->activate();
            fl_g->radio_stream_wav_bit_depth_32->activate();
            fl_g->radio_stream_wav_bit_depth_f32->activate();
        }
        else {
            fl_g->radio_stream_wav_bit_depth_u8->deactivate();
            fl_g->radio_stream_wav_bit_depth_16->deactivate();
            fl_g->radio_stream_wav_bit_depth_24->deactivate();
            fl_g->radio_stream_wav_bit_depth_32->deactivate();
            fl_g->radio_stream_wav_bit_depth_f32->deactivate();
        }
    }

    if (fl_g->slider_stream_flac_compression != NULL) fl_g->slider_stream_flac_compression->activate();
    backlog_set_protocol_widgets_active(true);
    sync_audio_filter_locks();
}

void deactivate_stream_ui_elements(void)
{
    if (fl_g->choice_stream_wav_codec != NULL) fl_g->choice_stream_wav_codec->deactivate();
    fl_g->choice_cfg_bitrate->deactivate();
    fl_g->choice_cfg_samplerate->deactivate();
    fl_g->choice_cfg_channel->deactivate();
    fl_g->choice_cfg_samplerate->deactivate();
    if (fl_g->choice_cfg_left_channel != NULL) fl_g->choice_cfg_left_channel->deactivate();
    if (fl_g->choice_cfg_right_channel != NULL) fl_g->choice_cfg_right_channel->deactivate();
    if (fl_g->choice_cfg_left_channel2 != NULL) fl_g->choice_cfg_left_channel2->deactivate();
    if (fl_g->choice_cfg_right_channel2 != NULL) fl_g->choice_cfg_right_channel2->deactivate();

    fl_g->choice_cfg_dev->deactivate();
    fl_g->choice_cfg_dev2->deactivate();
    fl_g->button_cfg_rescan_devices->deactivate();
    fl_g->choice_cfg_codec->deactivate();

    fl_g->choice_stream_mp3_enc_quality->deactivate();
    fl_g->choice_stream_mp3_stereo_mode->deactivate();
    fl_g->choice_stream_mp3_vbr_quality->deactivate();
    if (fl_g->choice_stream_mp3_bitrate != NULL) fl_g->choice_stream_mp3_bitrate->deactivate();
    fl_g->choice_stream_mp3_bitrate_mode->deactivate();
    fl_g->choice_stream_mp3_vbr_min_bitrate->deactivate();
    fl_g->choice_stream_mp3_vbr_max_bitrate->deactivate();
    fl_g->check_stream_mp3_force_min_bitrate->deactivate();
    if (fl_g->check_stream_mp3_vbr_old != NULL) fl_g->check_stream_mp3_vbr_old->deactivate();
    fl_g->choice_stream_mp3_resampling_freq->deactivate();
    fl_g->check_stream_mp3_activate_lowpass_freq->deactivate();
    fl_g->check_stream_mp3_activate_lowpass_width->deactivate();
    fl_g->check_stream_mp3_activate_highpass_freq->deactivate();
    fl_g->check_stream_mp3_activate_highpass_width->deactivate();
    fl_g->input_stream_mp3_lowpass_freq->deactivate();
    fl_g->input_stream_mp3_lowpass_width->deactivate();
    fl_g->input_stream_mp3_highpass_freq->deactivate();
    fl_g->input_stream_mp3_highpass_width->deactivate();

    fl_g->choice_stream_vorbis_vbr_quality->deactivate();
    if (fl_g->choice_stream_ogg_bitrate != NULL) fl_g->choice_stream_ogg_bitrate->deactivate();
    fl_g->choice_stream_vorbis_bitrate_mode->deactivate();
    fl_g->choice_stream_vorbis_vbr_min_bitrate->deactivate();
    fl_g->choice_stream_vorbis_vbr_max_bitrate->deactivate();

    fl_g->choice_stream_opus_quality->deactivate();
    if (fl_g->choice_stream_opus_bitrate != NULL) fl_g->choice_stream_opus_bitrate->deactivate();
    fl_g->choice_stream_opus_audio_type->deactivate();
    fl_g->choice_stream_opus_bandwidth->deactivate();
    fl_g->choice_stream_opus_bitrate_mode->deactivate();

    fl_g->choice_stream_aac_profile->deactivate();
    fl_g->choice_stream_aac_afterburner->deactivate();
    fl_g->choice_stream_aac_bitrate_mode->deactivate();

    if (fl_g->choice_stream_aac_bitrate != NULL) fl_g->choice_stream_aac_bitrate->deactivate();
    if (fl_g->choice_stream_aac_vbr_level != NULL) fl_g->choice_stream_aac_vbr_level->deactivate();

    fl_g->radio_stream_flac_bit_depth_16->deactivate();
    fl_g->radio_stream_flac_bit_depth_24->deactivate();

    if (fl_g->radio_stream_wav_bit_depth_16 != NULL) {
        fl_g->radio_stream_wav_bit_depth_u8->deactivate();
        fl_g->radio_stream_wav_bit_depth_16->deactivate();
        fl_g->radio_stream_wav_bit_depth_24->deactivate();
        fl_g->radio_stream_wav_bit_depth_32->deactivate();
        fl_g->radio_stream_wav_bit_depth_f32->deactivate();
    }
    if (fl_g->radio_stream_wav_bit_depth_4 != NULL) fl_g->radio_stream_wav_bit_depth_4->deactivate();
    if (fl_g->slider_stream_flac_compression != NULL) fl_g->slider_stream_flac_compression->deactivate();
    backlog_set_protocol_widgets_active(false);
    sync_audio_filter_locks();

    fl_g->button_cfg_import->deactivate();
}

/* Single source of truth for the stream settings lock.  While a stream is
   active or a connection attempt is in progress the streaming settings stay
   disabled; in every other state they are editable again.  Calling this from
   the connect/disconnect paths and from fill_cfg_widgets() prevents stale
   locks after autostream, failed reconnects or reopening the settings page. */
void sync_stream_ui_lock(void)
{
    if (stream_ui_locked()) {
        deactivate_stream_ui_elements();
    }
    else {
        activate_stream_ui_elements();
    }
}

void activate_rec_ui_elements(void)
{
    if (!stream_ui_locked()) {
        fl_g->choice_cfg_channel->activate();
        fl_g->choice_cfg_dev->activate();
        fl_g->choice_cfg_dev2->activate();
        fl_g->choice_cfg_samplerate->activate();
        if (fl_g->choice_cfg_left_channel != NULL) fl_g->choice_cfg_left_channel->activate();
        if (fl_g->choice_cfg_right_channel != NULL) fl_g->choice_cfg_right_channel->activate();
        if (fl_g->choice_cfg_left_channel2 != NULL) fl_g->choice_cfg_left_channel2->activate();
        if (fl_g->choice_cfg_right_channel2 != NULL) fl_g->choice_cfg_right_channel2->activate();
        fl_g->button_cfg_rescan_devices->activate();
        fl_g->button_cfg_import->activate();
    }

    fl_g->choice_rec_codec->activate();
    fl_g->choice_rec_bitrate->activate();

    fl_g->choice_rec_mp3_enc_quality->activate();
    fl_g->choice_rec_mp3_stereo_mode->activate();
    fl_g->choice_rec_mp3_vbr_quality->activate();
    fl_g->choice_rec_mp3_bitrate_mode->activate();
    fl_g->choice_rec_mp3_vbr_min_bitrate->activate();
    fl_g->choice_rec_mp3_vbr_max_bitrate->activate();
    fl_g->check_rec_mp3_force_min_bitrate->activate();
    if (fl_g->check_rec_mp3_vbr_old != NULL) fl_g->check_rec_mp3_vbr_old->activate();
    fl_g->choice_rec_mp3_resampling_freq->activate();
    fl_g->check_rec_mp3_activate_lowpass_freq->activate();
    fl_g->check_rec_mp3_activate_lowpass_width->activate();
    fl_g->check_rec_mp3_activate_highpass_freq->activate();
    fl_g->check_rec_mp3_activate_highpass_width->activate();
    if (fl_g->choice_rec_mp3_bitrate != NULL) fl_g->choice_rec_mp3_bitrate->activate();

    if (cfg.mp3_codec_rec.lowpass_freq_active == 1) {
        fl_g->input_rec_mp3_lowpass_freq->activate();
    }
    if (cfg.mp3_codec_rec.lowpass_width_active == 1) {
        fl_g->input_rec_mp3_lowpass_width->activate();
    }
    if (cfg.mp3_codec_rec.highpass_freq_active == 1) {
        fl_g->input_rec_mp3_highpass_freq->activate();
    }
    if (cfg.mp3_codec_rec.highpass_width_active == 1) {
        fl_g->input_rec_mp3_highpass_width->activate();
    }

    fl_g->choice_rec_vorbis_vbr_quality->activate();
    fl_g->choice_rec_vorbis_bitrate_mode->activate();
    fl_g->choice_rec_vorbis_vbr_min_bitrate->activate();
    fl_g->choice_rec_vorbis_vbr_max_bitrate->activate();
    if (fl_g->choice_rec_ogg_bitrate != NULL) fl_g->choice_rec_ogg_bitrate->activate();

    fl_g->choice_rec_opus_quality->activate();
    fl_g->choice_rec_opus_audio_type->activate();
    fl_g->choice_rec_opus_bandwidth->activate();
    fl_g->choice_rec_opus_bitrate_mode->activate();
    if (fl_g->choice_rec_opus_bitrate != NULL) fl_g->choice_rec_opus_bitrate->activate();

    fl_g->choice_rec_aac_profile->activate();
    fl_g->choice_rec_aac_afterburner->activate();
    fl_g->choice_rec_aac_bitrate_mode->activate();

    if (fl_g->choice_rec_aac_bitrate != NULL) fl_g->choice_rec_aac_bitrate->activate();
    if (fl_g->choice_rec_aac_vbr_level != NULL) fl_g->choice_rec_aac_vbr_level->activate();

    fl_g->radio_rec_flac_bit_depth_16->activate();
    fl_g->radio_rec_flac_bit_depth_24->activate();

    if (fl_g->choice_rec_wav_codec != NULL) fl_g->choice_rec_wav_codec->activate();
    if (cfg.wav_codec_rec.codec != 0) {
        fl_g->radio_rec_wav_bit_depth_16->deactivate();
        fl_g->radio_rec_wav_bit_depth_24->deactivate();
        fl_g->radio_rec_wav_bit_depth_32->deactivate();
        if (fl_g->radio_rec_wav_bit_depth_u8 != NULL) fl_g->radio_rec_wav_bit_depth_u8->deactivate();
        if (fl_g->radio_rec_wav_bit_depth_f32 != NULL) fl_g->radio_rec_wav_bit_depth_f32->deactivate();
    }
    else {
        fl_g->radio_rec_wav_bit_depth_16->activate();
        fl_g->radio_rec_wav_bit_depth_24->activate();
        fl_g->radio_rec_wav_bit_depth_32->activate();
        if (fl_g->radio_rec_wav_bit_depth_u8 != NULL) fl_g->radio_rec_wav_bit_depth_u8->activate();
        if (fl_g->radio_rec_wav_bit_depth_f32 != NULL) fl_g->radio_rec_wav_bit_depth_f32->activate();
    }

    if (fl_g->slider_rec_flac_compression != NULL) fl_g->slider_rec_flac_compression->activate();
    if (fl_g->choice_rec_vorbis_ogg_ext != NULL) fl_g->choice_rec_vorbis_ogg_ext->activate();
    for (int idx = 0; idx < 6; idx++) {
        int rows = fl_g->container_rows_rec[idx];
        for (int j = 0; j < rows && j < 4; j++) {
            Fl_Round_Button *r = fl_g->container_radio_rec[idx][j];
            if (r != NULL) {
                int en = 1;
                if (idx == 5 && j == 1 && !rec_wav_fmp4_supported()) en = 0;
                if (en) r->activate(); else r->deactivate();
                r->redraw();
            }
        }
    }
    sync_audio_filter_locks();
}

void deactivate_rec_ui_elements(void)
{
    fl_g->choice_rec_codec->deactivate();
    fl_g->choice_rec_bitrate->deactivate();
    fl_g->choice_cfg_channel->deactivate();
    fl_g->choice_cfg_dev->deactivate();
    fl_g->choice_cfg_dev2->deactivate();
    fl_g->choice_cfg_samplerate->deactivate();
    if (fl_g->choice_cfg_left_channel != NULL) fl_g->choice_cfg_left_channel->deactivate();
    if (fl_g->choice_cfg_right_channel != NULL) fl_g->choice_cfg_right_channel->deactivate();
    if (fl_g->choice_cfg_left_channel2 != NULL) fl_g->choice_cfg_left_channel2->deactivate();
    if (fl_g->choice_cfg_right_channel2 != NULL) fl_g->choice_cfg_right_channel2->deactivate();
    fl_g->button_cfg_rescan_devices->deactivate();

    fl_g->choice_rec_mp3_enc_quality->deactivate();
    fl_g->choice_rec_mp3_stereo_mode->deactivate();
    fl_g->choice_rec_mp3_vbr_quality->deactivate();
    if (fl_g->choice_rec_mp3_bitrate != NULL) fl_g->choice_rec_mp3_bitrate->deactivate();
    fl_g->choice_rec_mp3_bitrate_mode->deactivate();
    fl_g->choice_rec_mp3_vbr_min_bitrate->deactivate();
    fl_g->choice_rec_mp3_vbr_max_bitrate->deactivate();
    fl_g->check_rec_mp3_force_min_bitrate->deactivate();
    if (fl_g->check_rec_mp3_vbr_old != NULL) fl_g->check_rec_mp3_vbr_old->deactivate();
    fl_g->choice_rec_mp3_resampling_freq->deactivate();
    fl_g->check_rec_mp3_activate_lowpass_freq->deactivate();
    fl_g->check_rec_mp3_activate_lowpass_width->deactivate();
    fl_g->check_rec_mp3_activate_highpass_freq->deactivate();
    fl_g->check_rec_mp3_activate_highpass_width->deactivate();
    fl_g->input_rec_mp3_lowpass_freq->deactivate();
    fl_g->input_rec_mp3_lowpass_width->deactivate();
    fl_g->input_rec_mp3_highpass_freq->deactivate();
    fl_g->input_rec_mp3_highpass_width->deactivate();

    fl_g->choice_rec_vorbis_vbr_quality->deactivate();
    if (fl_g->choice_rec_ogg_bitrate != NULL) fl_g->choice_rec_ogg_bitrate->deactivate();
    fl_g->choice_rec_vorbis_bitrate_mode->deactivate();
    fl_g->choice_rec_vorbis_vbr_min_bitrate->deactivate();
    fl_g->choice_rec_vorbis_vbr_max_bitrate->deactivate();

    fl_g->choice_rec_opus_quality->deactivate();
    if (fl_g->choice_rec_opus_bitrate != NULL) fl_g->choice_rec_opus_bitrate->deactivate();
    fl_g->choice_rec_opus_audio_type->deactivate();
    fl_g->choice_rec_opus_bandwidth->deactivate();
    fl_g->choice_rec_opus_bitrate_mode->deactivate();

    fl_g->choice_rec_aac_profile->deactivate();
    fl_g->choice_rec_aac_afterburner->deactivate();
    fl_g->choice_rec_aac_bitrate_mode->deactivate();

    if (fl_g->choice_rec_aac_bitrate != NULL) fl_g->choice_rec_aac_bitrate->deactivate();
    if (fl_g->choice_rec_aac_vbr_level != NULL) fl_g->choice_rec_aac_vbr_level->deactivate();

    fl_g->radio_rec_flac_bit_depth_16->deactivate();
    fl_g->radio_rec_flac_bit_depth_24->deactivate();

    fl_g->radio_rec_wav_bit_depth_16->deactivate();
    fl_g->radio_rec_wav_bit_depth_24->deactivate();
    fl_g->radio_rec_wav_bit_depth_32->deactivate();
    if (fl_g->radio_rec_wav_bit_depth_u8 != NULL) fl_g->radio_rec_wav_bit_depth_u8->deactivate();
    if (fl_g->radio_rec_wav_bit_depth_f32 != NULL) fl_g->radio_rec_wav_bit_depth_f32->deactivate();
    if (fl_g->radio_rec_wav_bit_depth_4 != NULL) fl_g->radio_rec_wav_bit_depth_4->deactivate();
    if (fl_g->choice_rec_wav_codec != NULL) fl_g->choice_rec_wav_codec->deactivate();
    if (fl_g->slider_rec_flac_compression != NULL) fl_g->slider_rec_flac_compression->deactivate();
    if (fl_g->choice_rec_vorbis_ogg_ext != NULL) fl_g->choice_rec_vorbis_ogg_ext->deactivate();
    for (int idx = 0; idx < 6; idx++) {
        int rows = fl_g->container_rows_rec[idx];
        for (int j = 0; j < rows && j < 4; j++) {
            Fl_Round_Button *r = fl_g->container_radio_rec[idx][j];
            if (r != NULL) { r->deactivate(); r->redraw(); }
        }
    }
    sync_audio_filter_locks();

    fl_g->button_cfg_import->deactivate();
}

void lang_id_to_str(int lang_id, char **lang_str, int mapping_type)
{
    if (lang_id >= LANG_COUNT) {
        lang_id = 0;
    }

    if (mapping_type == LANG_MAPPING_NEW) {
        *lang_str = (char *)realloc(*lang_str, strlen(lang_array_new[lang_id]) + 1);
        snprintf(*lang_str, strlen(lang_array_new[lang_id]) + 1, "%s", lang_array_new[lang_id]);
    }
    else { // for compatibility with butt configurations <= 0.1.33
        *lang_str = (char *)realloc(*lang_str, strlen(lang_array_old[lang_id]) + 1);
        snprintf(*lang_str, strlen(lang_array_old[lang_id]) + 1, "%s", lang_array_old[lang_id]);
    }
}

int lang_str_to_id(char *lang_str)
{
    int lang_id = 0;

    for (int i = 0; i < LANG_COUNT; i++) {
        if (strcmp(lang_str, lang_array_new[i]) == 0) {
            lang_id = i;
        }
    }

    return lang_id;
}

// The following function *_on_main_thread can be called with Fl::awake() from any worker thread
void disconnect_on_main_thread(void *userdata)
{
    bool ask = *(bool *)userdata;
    button_disconnect_cb(ask);
}

void connect_on_main_thread(void *userdata)
{
    button_connect_cb();
}

void start_record_on_main_thread(void *userdata)
{
    bool ask = *(bool *)userdata;
    button_record_cb(ask);
}

void stop_record_on_main_thread(void *userdata)
{
    bool ask = *(bool *)userdata;
    stop_recording(ask);
}

void do_callback_on_main_thread(void *userdata)
{
    Fl_Widget *w = (Fl_Widget *)userdata;
    w->do_callback(w, (void *)CB_CALLED_BY_MIDI);
}

void update_slider_from_midi(Fl_Slider *slider, int command_id, int value)
{
    int mode = cfg.midi.commands[command_id].mode;
    int soft_takeover = cfg.midi.commands[command_id].soft_takeover;
    int &picked_up = cfg.midi.commands[command_id].picked_up;

    double min_internal_val = slider->minimum();
    double max_internal_val = slider->maximum();
    if (min_internal_val > max_internal_val) {
        min_internal_val = slider->maximum();
        max_internal_val = slider->minimum();
    }
    int new_midi_val = value;
    double current_internal_val = slider->value();
    int current_midi_val = (int)(round((current_internal_val - min_internal_val) / (max_internal_val - min_internal_val) * 127));
    double new_internal_val;
    int8_t midi_step;

    // Do not change the value if the new value is too far away from the current value to prevent jumping around
    if (soft_takeover == 1 && picked_up == 0 && mode == MIDI_MODE_ABSOLUTE && abs(new_midi_val - current_midi_val) > 5) {
        return;
    }

    if (mode == MIDI_MODE_ABSOLUTE) {
        picked_up = 1;
        new_internal_val = min_internal_val + new_midi_val * (max_internal_val - min_internal_val) / 127;
        slider->value(new_internal_val);
    }
    else { // mode == MIDI_MODE_RELATIVE
        if (mode == MIDI_MODE_RELATIVE_TWOS_COMPLEMENT) {
            midi_step = (int8_t)(new_midi_val < 64 ? new_midi_val : new_midi_val | 0x80); // Sign extent
        }
        else if (mode == MIDI_MODE_RELATIVE_BINARY_OFFSET) {
            midi_step = (int8_t)(new_midi_val - 64);
        }
        else if (mode == MIDI_MODE_RELATIVE_SIGN_MAGNITUDE) {
            int sign = (new_midi_val & 0x40) == 0 ? 1 : -1;
            midi_step = (int8_t)(sign * (new_midi_val & 0x3F));
        }
        else {
            print_info("Error: Invalid CC mode selected", 1);
            return;
        }

        double internal_step = midi_step * (max_internal_val - min_internal_val) / 63;
        new_internal_val = current_internal_val + internal_step;
        // Clamp to lower/upper limits of the slider
        new_internal_val = fmax(fmin(new_internal_val, max_internal_val), min_internal_val);
        slider->value(new_internal_val);

        printf("midi_step: %d\n", midi_step);
        printf("internal_step: %0.1f\n", internal_step);
        printf("new_internal_val: %0.1f\n", new_internal_val);
    }
    Fl::awake(do_callback_on_main_thread, slider);
}

int exec_midi_command(int command_id, int msg_type, int value)
{
    /*
    printf("command_type: %d\n", command_type);
    printf("command_id: %d\n", command_id);
    printf("value: %d\n", value);
    */
    static bool ask = false;

    Fl::lock();
    switch (command_id) {
    case MIDI_CMD_START_STOP_BROADCASTING:
        if (msg_type == MIDI_MSG_TYPE_CC) {
            if (value >= 64) {
                if (connected == false) {
                    Fl::awake(connect_on_main_thread, NULL);
                }
            }
            else {
                if (connected == true) {
                    Fl::awake(disconnect_on_main_thread, &ask);
                }
                else {
                    try_to_connect = 0;
                }
            }
        }
        else if (msg_type == MIDI_MSG_TYPE_NOTE_ON) {
            if (connected == false) {
                Fl::awake(connect_on_main_thread, NULL);
            }
            else {
                Fl::awake(disconnect_on_main_thread, &ask);
            }
        }
        break;
    case MIDI_CMD_START_BROADCASTING:
        if (connected == false) {
            Fl::awake(connect_on_main_thread, NULL);
        }
        break;
    case MIDI_CMD_STOP_BROADCASTING:
        Fl::awake(disconnect_on_main_thread, &ask);
        break;
    case MIDI_CMD_START_STOP_RECORDING:
        if (msg_type == MIDI_MSG_TYPE_CC) {
            if (value >= 64) {
                if (recording == false) {
                    Fl::awake(start_record_on_main_thread, &ask);
                }
            }
            else {
                Fl::awake(stop_record_on_main_thread, &ask);
            }
        }
        else if (msg_type == MIDI_MSG_TYPE_NOTE_ON) {
            if (recording == false) {
                Fl::awake(start_record_on_main_thread, &ask);
            }
            else {
                Fl::awake(stop_record_on_main_thread, &ask);
            }
        }
        break;
    case MIDI_CMD_START_RECORDING:
        if (recording == false) {
            Fl::awake(start_record_on_main_thread, &ask);
        }
        break;
    case MIDI_CMD_STOP_RECORDING:
        if (recording == true) {
            Fl::awake(stop_record_on_main_thread, &ask);
        }
        break;
    case MIDI_CMD_MASTER_GAIN:
        if (msg_type == MIDI_MSG_TYPE_CC) {
            update_slider_from_midi(fl_g->slider_gain, command_id, value);
        }
        break;
    case MIDI_CMD_STREAMING_GAIN:
        if (msg_type == MIDI_MSG_TYPE_CC) {
            update_slider_from_midi(fl_g->slider_mixer_streaming_gain, command_id, value);
        }
        break;
    case MIDI_CMD_RECORDING_GAIN:
        if (msg_type == MIDI_MSG_TYPE_CC) {
            update_slider_from_midi(fl_g->slider_mixer_recording_gain, command_id, value);
        }
        break;
    case MIDI_CMD_PRIMARY_DEV_VOL:
        if (msg_type == MIDI_MSG_TYPE_CC) {
            update_slider_from_midi(fl_g->slider_mixer_primary_device, command_id, value);
        }
        break;
    case MIDI_CMD_SECONDARY_DEV_VOL:
        if (msg_type == MIDI_MSG_TYPE_CC) {
            update_slider_from_midi(fl_g->slider_mixer_secondary_device, command_id, value);
        }
        break;
    case MIDI_CMD_CROSS_FADER:
        if (msg_type == MIDI_MSG_TYPE_CC) {
            update_slider_from_midi(fl_g->slider_mixer_cross_fader, command_id, value);
        }
        break;
    case MIDI_CMD_PRIMARY_DEV_MUTE_UNMUTE:
        fl_g->button_mixer_mute_primary_device->value(!fl_g->button_mixer_mute_primary_device->value());
        Fl::awake(do_callback_on_main_thread, fl_g->button_mixer_mute_primary_device);
        break;
    case MIDI_CMD_SECONDARY_DEV_MUTE_UNMUTE:
        fl_g->button_mixer_mute_secondary_device->value(!fl_g->button_mixer_mute_secondary_device->value());
        Fl::awake(do_callback_on_main_thread, fl_g->button_mixer_mute_secondary_device);
        break;
    }

    Fl::unlock();
    return 0;
}

int get_midi_ctrl_type(int midi_cmd)
{
    if (midi_cmd == MIDI_CMD_START_STOP_BROADCASTING || //
        midi_cmd == MIDI_CMD_START_STOP_RECORDING ||    //
        midi_cmd == MIDI_CMD_PRIMARY_DEV_MUTE_UNMUTE || //
        midi_cmd == MIDI_CMD_SECONDARY_DEV_MUTE_UNMUTE  //
    ) {
        return MIDI_CTRL_TYPE_BUTTON;
    }
    else {
        return MIDI_CTRL_TYPE_KNOB;
    }
}
