// aac encoding functions for butt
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

#ifndef AAC_ENCODE_H
#define AAC_ENCODE_H

#include "config.h"

#ifdef HAVE_LIBFDK_AAC

#include "aac_dll.h"
#include "xhe_dll.h"

struct fmp4_state;

struct aac_enc {
    HANDLE_AACENCODER handle;
    AACENC_InfoStruct info;
    void *xhe_handle;
    float *xhe_pcm;
    int xhe_pcm_len;
    int xhe_pcm_cap;
    int bitrate;
    int samplerate;        /* input sample rate (PCM fed to the encoder) */
    int out_samplerate;    /* encoder output sample rate (xHE may resample internally) */
    int channel;
    int bitrate_mode;
    int afterburner;
    int profile;
    int vbr_level;
    int mp4_mode;          /* write RAW access units for MP4 container */
    int live_mp4;          /* streaming: wrap RAW AUs in fMP4/CMAF (init + moof/mdat) */
    struct fmp4_state *fmp4;
    int raw_transport;     /* encoder currently opened in RAW transport */
    unsigned char asc[256];
    int asc_len;
    int mp4_started;       /* initialisation segment was written to the file */
    int raw_au_mode;       /* 1 = raw access units for Matroska (no fMP4 mux) */
    int raw_au_head;
    int raw_au_tail;
    unsigned char *raw_au_data[1024];
    int raw_au_len[1024];
    uint32_t raw_au_dur[1024];
    int raw_au_sync[1024];
    volatile int state;
};

enum {
    AAC_READY = 0,
    AAC_BUSY = 1,
};

int aac_enc_init(aac_enc *aac);
int aac_enc_encode(aac_enc *aac, float *pcm_buf, char *enc_buf, int samples, int enc_buf_size);
int aac_enc_get_samplerate(aac_enc *aac);
int aac_enc_reinit(aac_enc *aac);
int aac_enc_flush_file(aac_enc *aac, FILE *file);
int aac_enc_record_header(aac_enc *aac, FILE *file);
int aac_enc_pop_frame(aac_enc *aac, char *out, int out_cap, int *len,
                      uint32_t *dur, int *sync);
int aac_enc_get_private(aac_enc *aac, const unsigned char **buf);
int aac_enc_get_output_samplerate(aac_enc *aac);
int aac_enc_stream_begin(aac_enc *aac);
void aac_enc_close(aac_enc *aac);

#endif // HAVE_LIBFDK_AAC

extern int g_aac_lib_available;

#endif // AAC_ENCODE_H
