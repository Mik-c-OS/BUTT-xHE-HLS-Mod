// config functions for butt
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

#ifndef CFG_H
#define CFG_H

#ifndef BUILD_CLIENT
#include "port_audio.h"
#endif
#include "parseconfig.h"

enum {
    SHOUTCAST = 0,
    ICECAST = 1,
    RADIOCO = 2,
    WEBRTC = 3,
};

enum {
    ICECAST_PROTOCOL_PUT = 0,
    ICECAST_PROTOCOL_SOURCE = 1,
};

enum {
    CHOICE_STEREO = 0,
    CHOICE_MONO = 1,
};

enum {
    CHOICE_MP3 = 0,
    CHOICE_OGG = 1,
    CHOICE_OPUS = 2,
    CHOICE_AAC = 3,
    CHOICE_FLAC = 4,
    CHOICE_WAV = 5,
};

enum {
    CHOICE_CBR = 0,
    CHOICE_VBR = 1,
    CHOICE_ABR = 2,
};

enum {
    CHOICE_TYPE_MUSIC = 0,
    CHOICE_TYPE_SPEECH = 1,
};

enum {
    CHOICE_AAC_PROFILE_AUTO = 0,
    CHOICE_AAC_PROFILE_AAC_LC = 1,
    CHOICE_AAC_PROFILE_HE_AACv1 = 2,
    CHOICE_AAC_PROFILE_HE_AACv2 = 3,
    CHOICE_AAC_PROFILE_XHE = 4,
};

enum {
    CHOICE_MP3_RESAMPLING_DISABLED = 0,
    CHOICE_MP3_RESAMPLING_8000 = 1,
    CHOICE_MP3_RESAMPLING_11025 = 2,
    CHOICE_MP3_RESAMPLING_12000 = 3,
    CHOICE_MP3_RESAMPLING_16000 = 4,
    CHOICE_MP3_RESAMPLING_22050 = 5,
    CHOICE_MP3_RESAMPLING_24000 = 6,
    CHOICE_MP3_RESAMPLING_32000 = 7,
    CHOICE_MP3_RESAMPLING_44100 = 8,
    CHOICE_MP3_RESAMPLING_48000 = 9,
};

enum {
    LANG_MAPPING_OLD = 0,
    LANG_MAPPING_NEW = 1,
};

enum {
    LANG_COUNT = 8,
};

enum {
    MIDI_COMMANDS_COUNT = 14,
};

enum {
    APP_ARTIST_FIRST = 0,
    APP_TITLE_FIRST = 1,
};

enum {
    VU_MODE_GRADIENT = 0,
    VU_MODE_SOLID = 1,
};

enum {
    REMEMBER_BY_ID = 0,
    REMEMBER_BY_NAME = 1,
};

extern const char *lang_array_new[];
extern const char *lang_array_old[];
extern const char CONFIG_FILE[];
extern const char CONFIG_SUBDIR[];

typedef struct {
    char *name;
    char *addr;
    char *pwd;
    char *mount;       // mountpoint for icecast server
    char *usr;         // user for icecast server
    char *cert_hash;   // sha256 hash of trusted certificate
    char *webrtc_ice;  // ICE server for WebRTC
    char *webrtc_whip; // WHIP URL for WebRTC
    char *webrtc_auth; // WHIP URL Bearer Token for WebRTC
    char *custom_listener_url;
    char *custom_listener_mount;
    int port;
    int type;             // SHOUTCAST, ICECAST or WEBRTC
    int tls;              // use tls: 0 = no, 1 = yes
    int icecast_protocol; // Icecast protocol: 0 = PUT, 1 = SOURCE
} server_t;

typedef struct {
    int enabled;
    int channel;       // Any, or 1-16
    int msg_num;       // CC number
    int msg_type;      // Currently unused
    int mode;          // CC Mode. Absolute or relative
    int soft_takeover; // If active, value jumps are prevented
    int picked_up;     // 0 = not picked up, 1 = picked up (Only relevant if soft_takeover is active)
} midi_command_t;

typedef struct {
    char *name;
    char *desc; // description
    char *genre;
    char *url;
    char *irc;
    char *icq;
    char *aim;
    char *pub;
    int expand_variables;
} icy_t;

typedef struct {
    int selected_srv;
    int selected_icy;

    struct {
        char *srv;
        char *icy;
        char *srv_ent;
        char *icy_ent;
        char *song;
        char *song_path;
        FILE *song_fd;
        char *song_prefix;
        char *song_suffix;
        int song_delay;
        int song_update; // 1 = song info will be read from file
        int read_last_line;
        int app_update;
        int app_update_service;
        int app_artist_title_order;
        char *song_update_url;
        int song_update_url_active;
        int song_update_url_interval;
        int num_of_srv;
        int num_of_icy;
        int bg_color, txt_color;
        int connect_at_startup;
        int force_reconnecting;
        int reconnect_delay;
        float silence_threshold; // timeout duration of automatic stream stop
        float signal_threshold;  // timeout duration of automatic stream start
        int signal_detection;
        int silence_detection;
        int check_for_update;
        int check_for_buttm;
        int start_agent;
        int minimize_to_tray;
        int disable_log;
        float gain;
        char *log_file;
        char *ic_charset;
    } main;

    struct {
        int dev_count;
        int dev_num;
        int dev2_num;
        char *dev_name;
        char *dev2_name;
        int dev_remember; // Remember device by ID or Name
        snd_dev_t **pcm_list;
        int samplerate;
        int resolution;
        int channel;
        int left_ch;
        int right_ch;
        int left_ch2;
        int right_ch2;
        int bitrate;
        int buffer_ms;
        int resample_mode;
        int resampler_active;     /* streaming output resampler */
        int resampler_freq;
        int resampler_active_rec; /* recording output resampler */
        int resampler_freq_rec;
        float silence_level;
        float signal_level;
        int disable_signal_detection;
        int disable_dithering;
        int confirm_stop; // ask before closing butt while streaming
        char *codec;
    } audio;

    struct {
        char *dev_name;
        midi_command_t commands[MIDI_COMMANDS_COUNT];
    } midi;

    struct {
        int channel;
        int bitrate;
        int quality;
        int samplerate;
        char *codec;
        char *filename;
        char *folder;
        char *path;
        FILE *fd;
        int start_rec;
        int stop_rec;
        int overwrite_files;
        int rec_after_launch;
        int split_time;
        int sync_to_hour;
        int mp4_container;
        int confirm_stop; // ask before aborting a running recording
        float silence_threshold;
        float signal_threshold;
        int signal_detection;
        int silence_detection;
    } rec;

    struct {
        char *cert_file;
        char *cert_dir;
    } tls;

    struct {
        int equalizer_stream;
        int equalizer_rec;
        char *eq_preset;
        double eq_gain[13]; // must match EQ_BAND_COUNT in dsp.hpp
        int lowpass_active;
        float lowpass_freq;
        int compressor_stream;
        int compressor_rec;
        int aggressive_mode;
        double threshold, ratio, attack, release, makeup_gain;
    } dsp;

    struct {
        double primary_device_gain;
        int primary_device_muted;
        int secondary_device_muted;
        double secondary_device_gain;
        double streaming_gain;
        double recording_gain;
        double cross_fader;
        float primary_X_fader;
        float secondary_X_fader;
    } mixer;

    struct {
        int attach;
        int ontop;
        int lcd_auto;
        int default_stream_info;
        int hide_log_window;
        int remember_pos;
        int window_height;
        int x_pos, y_pos;
        char *lang_str;
        int vu_mode;
        int always_show_vu_tabs;
        int vu_low_color;
        int vu_mid_color;
        int vu_high_color;
        int vu_mid_range_start;
        int vu_high_range_start;
        int start_minimized;
        int disable_gain_slider;
        int crash_logger;
        int show_listeners;
        int listeners_update_rate;
        int option01;
        int option02;
        int option03;
        int option04;
        char *window_title;
        int screen_scale;
    } gui;

    struct {
        int enc_quality;
        int stereo_mode; /* 0=Auto, 1=Stereo, 2=Joint Stereo, 3=Mono */
        int bitrate_mode;
        float vbr_quality;
        int vbr_old; /* use LAME's older VBR implementation (vbr_rh) */
        int vbr_min_bitrate;
        int vbr_max_bitrate;
        int vbr_force_min_bitrate;
        int resampling_freq;
        int lowpass_freq_active;
        float lowpass_freq;
        int lowpass_width_active;
        float lowpass_width;
        int highpass_freq_active;
        float highpass_freq;
        int highpass_width_active;
        float highpass_width;
        int proto_classic; /* classic progressive stream (/mount) */
        int proto_hls;     /* HLS (ES packed audio or fMP4) */
        int proto_dash;    /* DASH (ES packed audio or fMP4) */
        int classic_fmp4;  /* classic stream: 0 = raw MPEG audio ES (default), 1 = fMP4 */
        int hls_fmp4;      /* HLS/DASH target: 0 = MPEG audio ES (default), 1 = fMP4 */

    } mp3_codec_stream;

    struct {
        int enc_quality;
        int stereo_mode; /* 0=Auto, 1=Stereo, 2=Joint Stereo, 3=Mono */
        int bitrate_mode;
        float vbr_quality;
        int vbr_old; /* use LAME's older VBR implementation (vbr_rh) */
        int vbr_min_bitrate;
        int vbr_max_bitrate;
        int vbr_force_min_bitrate;
        int resampling_freq;
        int lowpass_freq_active;
        float lowpass_freq;
        int lowpass_width_active;
        float lowpass_width;
        int highpass_freq_active;
        float highpass_freq;
        int highpass_width_active;
        float highpass_width;
        int container; /* 0 = MPEG Audio ES (.mp3), 1 = RIFF WAV (.wav), 2 = fMP4 (.m4a), 3 = MKV (.mka) */
    } mp3_codec_rec;

    struct {
        int bitrate_mode;
        float vbr_quality; /* actual encoder quality, 0.0 .. 1.0 (may be negative with aoTuV) */
        int vbr_min_bitrate;
        int vbr_max_bitrate;
        int proto_classic; /* classic progressive stream (/mount) */
        int proto_hls;     /* WebM HLS stream (experimental) */
        int proto_dash;    /* WebM DASH stream */
        int classic_webm;  /* 0 = Ogg (native), 1 = WebM for the classic stream */
    } vorbis_codec_stream;

    struct {
        int bitrate_mode;
        float vbr_quality; /* actual encoder quality, 0.0 .. 1.0 (may be negative with aoTuV) */
        int vbr_min_bitrate;
        int vbr_max_bitrate;
        int container; /* 0 = Ogg (.ogg/.oga), 1 = WebM/MKV (.mka/.webm) */
        int ogg_ext;   /* 0 = .ogg, 1 = .oga */
    } vorbis_codec_rec;

    struct {
        int bitrate_mode;
        int quality;
        int audio_type;
        int bandwidth;
        int proto_classic; /* classic progressive stream (/mount) */
        int proto_hls;     /* HLS with fMP4/CMAF (or experimental WebM) */
        int proto_dash;    /* DASH with fMP4/CMAF (or WebM) */
        int container;     /* HLS/DASH target: 0 = fMP4/CMAF (default), 1 = WebM */
        int classic_container; /* classic stream: 0 = Ogg (native), 1 = fMP4, 2 = WebM */
    } opus_codec_stream;

    struct {
        int bitrate_mode;
        int quality;
        int audio_type;
        int bandwidth;
        int container; /* 0 = Ogg (.opus), 1 = fMP4 (.m4a) */
    } opus_codec_rec;

    struct {
        int bitrate_mode;
        int profile;
        int afterburner;
        int vbr_level;
        int classic_fmp4; /* classic stream: 0 = raw ADTS/LOAS (legacy default), 1 = fMP4 */
        int proto_classic;
        int proto_hls;
        int proto_dash;
    } aac_codec_stream;

    struct {
        int bitrate_mode;
        int profile;
        int afterburner;
        int vbr_level;
        int container; /* 0 = raw ADTS/LATM-LOAS (.aac), 1 = MP4/M4A (.m4a), 2 = MKV (.mka) */
    } aac_codec_rec;

    struct {
        int bit_depth;
        int compression;
        int proto_classic; /* classic progressive stream (/mount) */
        int proto_hls;     /* HLS with fMP4/CMAF */
        int proto_dash;    /* DASH with fMP4/CMAF */
        int classic_fmp4;  /* classic stream: 0 = Ogg FLAC (native), 1 = fMP4 */
    } flac_codec_stream;

    struct {
        int bit_depth;
        int compression;
        int container; /* 0 = Ogg FLAC (.flac), 1 = fMP4/MP4 (.m4a), 2 = MKV (.mka) */
    } flac_codec_rec;

    struct {
        int bit_depth; /* 8, 16, 24, 32 (straight PCM) */
        int float32;   /* 1 = 32 bit IEEE float (f32) */
        int codec;     /* 0=PCM/float, 1=IMA-ADPCM, 3=A-law, 4=u-law, 5=GSM 6.10 */
        int proto_classic; /* classic progressive stream (/mount) */
        int proto_hls;     /* HLS (fMP4, experimental for WAV) */
        int proto_dash;    /* DASH (fMP4, experimental for WAV) */
        int pcm_endianness; /* fMP4 PCM byte order: 0 = big endian (LE->BE), 1 = little endian (force LE) */
        int enable_experimental_streaming;
        int enable_extra_codecs;
    } wav_codec_stream;

    struct {
        int bit_depth; /* 8 = unsigned 8 bit, 16, 24, 32 = signed PCM (32 also float when float32=1) */
        int float32;   /* 1 = 32 bit IEEE float (f32) */
        int adpcm;     /* legacy flag: 1 = IMA-ADPCM (WAVE tag 0x0011) */
        int codec;     /* 0=PCM/float, 1=IMA-ADPCM, 2=MS-ADPCM, 3=A-law, 4=u-law, 5=GSM 6.10 */
        int container; /* 0 = RIFF WAV (.wav), 1 = MKV (.mka), 2 = fMP4 (.m4a) */
    } wav_codec_rec;

    server_t **srv;
    icy_t **icy;

} config_t;

extern char *cfg_path; // Path to config file
extern config_t cfg;   // Holds config parameters
#if !defined(__APPLE__) && !defined(WIN32)
extern char *jack_client_name; // JACK client name
#endif

int cfg_write_file(char *path); // Writes current config_t struct to path or cfg_path if path is NULL
int cfg_set_values(char *path); // Reads config file from path or cfg_path if path is NULL and fills the config_t struct
int cfg_create_default(void);   // Creates a default config file, if there isn't one yet

#endif
