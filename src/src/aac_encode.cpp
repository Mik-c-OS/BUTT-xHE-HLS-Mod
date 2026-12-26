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

#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include "config.h"
#include "FLTK/fl_funcs.h"
#include "cfg.h"
#include "aac_encode.h"
#include "wav_header.h"
#include "util.h"

int g_aac_lib_available = 0;
int g_xhe_lib_available = 0;

#ifdef HAVE_LIBFDK_AAC

static void xhe_pcm_reset(aac_enc *aac)
{
    if (aac->xhe_pcm != NULL) {
        free(aac->xhe_pcm);
    }
    aac->xhe_pcm = NULL;
    aac->xhe_pcm_len = 0;
    aac->xhe_pcm_cap = 0;
}

static int xhe_pcm_reserve(aac_enc *aac, int samples)
{
    if (samples <= aac->xhe_pcm_cap) {
        return 0;
    }
    int new_cap = aac->xhe_pcm_cap > 0 ? aac->xhe_pcm_cap : 8192;
    while (new_cap < samples) {
        new_cap *= 2;
    }
    float *new_buf = (float *)realloc(aac->xhe_pcm, (size_t)new_cap * sizeof(float));
    if (new_buf == NULL) {
        return 1;
    }
    aac->xhe_pcm = new_buf;
    aac->xhe_pcm_cap = new_cap;
    return 0;
}

/* ---------------- fragmented MP4/CMAF muxer for AAC ----------------
 * The stream/recording layout is a CMAF-style fragmented MP4: one
 * initialisation segment (ftyp + moov) followed by media fragments
 * (moof + mdat).  Every AAC access unit from the RAW transport becomes one
 * MP4 sample.  For live streaming segments are cut on Immediate Playout
 * Frames so that each HLS/DASH segment starts with an independent random
 * access point.  Recordings are fragmented about once per second (or after
 * two seconds at the latest), so an aborted recording or a copy of the
 * active file stays playable without a trailing moov atom.
 */

typedef struct {
    unsigned char *data;
    size_t len;
    size_t cap;
    int err;
} fmp4_buf;

typedef struct fmp4_sample {
    uint32_t dur;
    uint32_t size;
    uint32_t flags;
} fmp4_sample;

struct fmp4_state {
    fmp4_buf out;
    size_t out_pos;
    unsigned char *frag;
    size_t frag_len;
    size_t frag_cap;
    fmp4_sample *samples;
    int nsamples;
    int cap_samples;
    uint32_t frag_dur;
    uint64_t next_bt;
    uint32_t seq;
    uint32_t timescale;
    uint32_t frame_len;
};

static int fmp4_buf_reserve(fmp4_buf *b, size_t extra)
{
    if (b->err) {
        return 1;
    }
    if (b->len + extra <= b->cap) {
        return 0;
    }
    size_t ncap = b->cap > 0 ? b->cap : 1024;
    while (ncap < b->len + extra) {
        if (ncap > ((size_t)-1) / 2) {
            b->err = 1;
            return 1;
        }
        ncap *= 2;
    }
    unsigned char *nd = (unsigned char *)realloc(b->data, ncap);
    if (nd == NULL) {
        b->err = 1;
        return 1;
    }
    b->data = nd;
    b->cap = ncap;
    return 0;
}

static void fmp4_put(fmp4_buf *b, const void *src, size_t n)
{
    if (n == 0 || b->err) {
        return;
    }
    if (fmp4_buf_reserve(b, n) != 0) {
        return;
    }
    memcpy(b->data + b->len, src, n);
    b->len += n;
}

static void fmp4_u8(fmp4_buf *b, unsigned v)
{
    unsigned char c = (unsigned char)v;
    fmp4_put(b, &c, 1);
}

static void fmp4_u16(fmp4_buf *b, uint16_t v)
{
    unsigned char c[2];
    c[0] = (unsigned char)(v >> 8);
    c[1] = (unsigned char)v;
    fmp4_put(b, c, 2);
}

static void fmp4_u32(fmp4_buf *b, uint32_t v)
{
    unsigned char c[4];
    c[0] = (unsigned char)(v >> 24);
    c[1] = (unsigned char)(v >> 16);
    c[2] = (unsigned char)(v >> 8);
    c[3] = (unsigned char)v;
    fmp4_put(b, c, 4);
}

static void fmp4_u64(fmp4_buf *b, uint64_t v)
{
    fmp4_u32(b, (uint32_t)(v >> 32));
    fmp4_u32(b, (uint32_t)v);
}

static void fmp4_zeros(fmp4_buf *b, int n)
{
    static const unsigned char z[32] = {0};
    while (n > 0) {
        int c = n > 32 ? 32 : n;
        fmp4_put(b, z, (size_t)c);
        n -= c;
    }
}

static size_t fmp4_box_begin(fmp4_buf *b, const char *type)
{
    size_t off = b->len;
    fmp4_u32(b, 0);
    fmp4_put(b, type, 4);
    return off;
}

static void fmp4_box_end(fmp4_buf *b, size_t off)
{
    if (b->err || b->len < off + 4) {
        return;
    }
    uint32_t sz = (uint32_t)(b->len - off);
    unsigned char *p = b->data + off;
    p[0] = (unsigned char)(sz >> 24);
    p[1] = (unsigned char)(sz >> 16);
    p[2] = (unsigned char)(sz >> 8);
    p[3] = (unsigned char)sz;
}

static void fmp4_matrix(fmp4_buf *b)
{
    fmp4_u32(b, 0x00010000); fmp4_u32(b, 0); fmp4_u32(b, 0);
    fmp4_u32(b, 0); fmp4_u32(b, 0x00010000); fmp4_u32(b, 0);
    fmp4_u32(b, 0); fmp4_u32(b, 0); fmp4_u32(b, 0x40000000);
}

static void fmp4_extlen(fmp4_buf *b, uint32_t len)
{
    fmp4_u8(b, 0x80 | ((len >> 21) & 0x7f));
    fmp4_u8(b, 0x80 | ((len >> 14) & 0x7f));
    fmp4_u8(b, 0x80 | ((len >> 7) & 0x7f));
    fmp4_u8(b, len & 0x7f);
}

static void fmp4_free_state(fmp4_state *st)
{
    if (st == NULL) {
        return;
    }
    free(st->out.data);
    free(st->frag);
    free(st->samples);
    free(st);
}

static void aac_raw_queue_clear(aac_enc *aac)
{
    if (aac == NULL) return;
    while (aac->raw_au_head != aac->raw_au_tail) {
        int h = aac->raw_au_head & 1023;
        free(aac->raw_au_data[h]);
        aac->raw_au_data[h] = NULL;
        aac->raw_au_head++;
    }
    aac->raw_au_head = 0;
    aac->raw_au_tail = 0;
}

static void aac_raw_queue_push(aac_enc *aac, const unsigned char *data, int len,
                               uint32_t dur, int sync)
{
    int t;
    if (aac == NULL || data == NULL || len <= 0) return;
    if (aac->raw_au_tail - aac->raw_au_head >= 1024) {
        /* queue is drained after every encode call; keep the newest data */
        int h = aac->raw_au_head & 1023;
        free(aac->raw_au_data[h]);
        aac->raw_au_data[h] = NULL;
        aac->raw_au_head++;
    }
    t = aac->raw_au_tail & 1023;
    aac->raw_au_data[t] = (unsigned char *)malloc((size_t)len);
    if (aac->raw_au_data[t] == NULL) return;
    memcpy(aac->raw_au_data[t], data, (size_t)len);
    aac->raw_au_len[t] = len;
    aac->raw_au_dur[t] = dur;
    aac->raw_au_sync[t] = sync;
    aac->raw_au_tail++;
}

int aac_enc_pop_frame(aac_enc *aac, char *out, int out_cap, int *len,
                      uint32_t *dur, int *sync)
{
    int h;
    if (aac == NULL || out == NULL || len == NULL || dur == NULL || sync == NULL) return 0;
    if (aac->raw_au_head == aac->raw_au_tail) return 0;
    h = aac->raw_au_head & 1023;
    if (aac->raw_au_len[h] > out_cap) {
        free(aac->raw_au_data[h]);
        aac->raw_au_data[h] = NULL;
        aac->raw_au_head++;
        return 0;
    }
    memcpy(out, aac->raw_au_data[h], (size_t)aac->raw_au_len[h]);
    *len = aac->raw_au_len[h];
    *dur = aac->raw_au_dur[h];
    *sync = aac->raw_au_sync[h];
    free(aac->raw_au_data[h]);
    aac->raw_au_data[h] = NULL;
    aac->raw_au_head++;
    return 1;
}

int aac_enc_get_private(aac_enc *aac, const unsigned char **buf)
{
    if (aac == NULL || buf == NULL || aac->asc_len <= 0) return 0;
    *buf = aac->asc;
    return aac->asc_len;
}

int aac_enc_get_output_samplerate(aac_enc *aac)
{
    if (aac == NULL) return 0;
    if (aac->xhe_handle != NULL && aac->out_samplerate > 0) return aac->out_samplerate;
    return aac_enc_get_samplerate(aac);
}

static uint32_t fmp4_output_samplerate(const aac_enc *aac)
{
    /* xHE-AAC may resample internally (e.g. 32 kHz in -> 48 kHz out). The
       container timescale and mp4a sample rate must describe the decoded
       (output) rate, not the PCM input rate. */
    if (aac->out_samplerate > 0) {
        return (uint32_t)aac->out_samplerate;
    }
    return (uint32_t)aac->samplerate;
}

static int fmp4_build_init(aac_enc *aac)
{
    fmp4_state *st = aac->fmp4;
    fmp4_buf *b;
    uint32_t sr = fmp4_output_samplerate(aac);
    uint32_t asc_len = (uint32_t)aac->asc_len;
    uint32_t br = (uint32_t)aac->bitrate * 1000u;
    size_t b_ftyp, b_moov, b_mvhd, b_trak, b_tkhd, b_mdia, b_mdhd, b_hdlr;
    size_t b_minf, b_smhd, b_dinf, b_dref, b_url, b_stbl, b_stsd;
    size_t b_mp4a, b_esds, b_stts, b_stsc, b_stsz, b_stco, b_mvex, b_trex;

    if (st == NULL || aac->asc_len <= 0) {
        return 1;
    }
    b = &st->out;

    /* ftyp: ISO base media, CMAF and DASH compatible */
    b_ftyp = fmp4_box_begin(b, "ftyp");
    fmp4_put(b, "iso6", 4);
    fmp4_u32(b, 0);
    fmp4_put(b, "iso6", 4);
    fmp4_put(b, "isom", 4);
    fmp4_put(b, "cmfc", 4);
    fmp4_put(b, "mp41", 4);
    fmp4_put(b, "mp42", 4);
    fmp4_put(b, "dash", 4);
    fmp4_box_end(b, b_ftyp);

    b_moov = fmp4_box_begin(b, "moov");

    b_mvhd = fmp4_box_begin(b, "mvhd");
    fmp4_u32(b, 0);                    /* version 0, flags 0 */
    fmp4_u32(b, 0); fmp4_u32(b, 0);    /* creation, modification */
    fmp4_u32(b, sr);
    fmp4_u32(b, 0);                    /* duration: live/fragmented */
    fmp4_u32(b, 0x00010000);           /* rate */
    fmp4_u16(b, 0x0100);               /* volume */
    fmp4_zeros(b, 10);
    fmp4_matrix(b);
    fmp4_zeros(b, 24);
    fmp4_u32(b, 2);                    /* next_track_ID */
    fmp4_box_end(b, b_mvhd);

    b_trak = fmp4_box_begin(b, "trak");

    b_tkhd = fmp4_box_begin(b, "tkhd");
    fmp4_u32(b, 0x00000007);           /* version 0, flags enabled|in_movie|in_preview */
    fmp4_u32(b, 0); fmp4_u32(b, 0);    /* creation, modification */
    fmp4_u32(b, 1);                    /* track_ID */
    fmp4_u32(b, 0);                    /* reserved */
    fmp4_u32(b, 0);                    /* duration */
    fmp4_zeros(b, 8);
    fmp4_u16(b, 0); fmp4_u16(b, 0);    /* layer, alternate_group */
    fmp4_u16(b, 0x0100); fmp4_u16(b, 0);
    fmp4_matrix(b);
    fmp4_u32(b, 0); fmp4_u32(b, 0);    /* width, height */
    fmp4_box_end(b, b_tkhd);

    b_mdia = fmp4_box_begin(b, "mdia");

    b_mdhd = fmp4_box_begin(b, "mdhd");
    fmp4_u32(b, 0);
    fmp4_u32(b, 0); fmp4_u32(b, 0);
    fmp4_u32(b, sr);
    fmp4_u32(b, 0);
    fmp4_u16(b, 0x55c4); fmp4_u16(b, 0);
    fmp4_box_end(b, b_mdhd);

    b_hdlr = fmp4_box_begin(b, "hdlr");
    fmp4_u32(b, 0);                    /* version 0, flags 0 */
    fmp4_u32(b, 0);                    /* pre_defined */
    fmp4_put(b, "soun", 4);
    fmp4_zeros(b, 12);
    fmp4_u8(b, 0);
    fmp4_box_end(b, b_hdlr);

    b_minf = fmp4_box_begin(b, "minf");

    b_smhd = fmp4_box_begin(b, "smhd");
    fmp4_u32(b, 0);                    /* version 0, flags 0 */
    fmp4_u16(b, 0);                    /* balance */
    fmp4_u16(b, 0);                    /* reserved */
    fmp4_box_end(b, b_smhd);

    b_dinf = fmp4_box_begin(b, "dinf");
    b_dref = fmp4_box_begin(b, "dref");
    fmp4_u32(b, 0);                    /* version 0, flags 0 */
    fmp4_u32(b, 1);                    /* entry_count */
    b_url = fmp4_box_begin(b, "url ");
    fmp4_u32(b, 1);                    /* self-contained */
    fmp4_box_end(b, b_url);
    fmp4_box_end(b, b_dref);
    fmp4_box_end(b, b_dinf);

    b_stbl = fmp4_box_begin(b, "stbl");

    b_stsd = fmp4_box_begin(b, "stsd");
    fmp4_u32(b, 0);
    fmp4_u32(b, 1);
    b_mp4a = fmp4_box_begin(b, "mp4a");
    fmp4_zeros(b, 6);
    fmp4_u16(b, 1);                    /* data_reference_index */
    fmp4_u16(b, 0);                    /* version */
    fmp4_u16(b, 0);                    /* revision */
    fmp4_u32(b, 0);                    /* vendor */
    fmp4_u16(b, (uint16_t)aac->channel);
    fmp4_u16(b, 16);                   /* samplesize */
    fmp4_u16(b, 0); fmp4_u16(b, 0);
    fmp4_u32(b, sr << 16);
    b_esds = fmp4_box_begin(b, "esds");
    fmp4_u32(b, 0);                    /* version 0, flags 0 */
    fmp4_u8(b, 0x03);                  /* ES_Descriptor */
    fmp4_extlen(b, 32 + asc_len);
    fmp4_u16(b, 0);                    /* ES_ID */
    fmp4_u8(b, 0);                     /* flags */
    fmp4_u8(b, 0x04);                  /* DecoderConfigDescriptor */
    fmp4_extlen(b, 24 + asc_len);
    fmp4_u8(b, 0x40);                  /* objectTypeIndication: MPEG-4 audio */
    fmp4_u8(b, 0x15);                  /* streamType: audio, upStream=0, reserved=1 */
    fmp4_u8(b, 0); fmp4_u16(b, 0);     /* bufferSizeDB (3 bytes) */
    fmp4_u32(b, br);                   /* maxBitrate */
    fmp4_u32(b, br);                   /* avgBitrate */
    fmp4_u8(b, 0x05);                  /* DecoderSpecificInfo */
    fmp4_extlen(b, asc_len);
    fmp4_put(b, aac->asc, asc_len);
    fmp4_u8(b, 0x06);                  /* SLConfigDescriptor */
    fmp4_extlen(b, 1);
    fmp4_u8(b, 0x02);
    fmp4_box_end(b, b_esds);
    fmp4_box_end(b, b_mp4a);
    fmp4_box_end(b, b_stsd);

    b_stts = fmp4_box_begin(b, "stts");
    fmp4_u32(b, 0); fmp4_u32(b, 0);
    fmp4_box_end(b, b_stts);

    b_stsc = fmp4_box_begin(b, "stsc");
    fmp4_u32(b, 0); fmp4_u32(b, 0);
    fmp4_box_end(b, b_stsc);

    b_stsz = fmp4_box_begin(b, "stsz");
    fmp4_u32(b, 0); fmp4_u32(b, 0); fmp4_u32(b, 0);
    fmp4_box_end(b, b_stsz);

    b_stco = fmp4_box_begin(b, "stco");
    fmp4_u32(b, 0); fmp4_u32(b, 0);
    fmp4_box_end(b, b_stco);

    fmp4_box_end(b, b_stbl);
    fmp4_box_end(b, b_minf);
    fmp4_box_end(b, b_mdia);
    fmp4_box_end(b, b_trak);

    b_mvex = fmp4_box_begin(b, "mvex");
    b_trex = fmp4_box_begin(b, "trex");
    fmp4_u32(b, 0);
    fmp4_u32(b, 1);                    /* track_ID */
    fmp4_u32(b, 1);                    /* default_sample_description_index */
    fmp4_u32(b, st->frame_len);        /* default_sample_duration */
    fmp4_u32(b, 0);                    /* default_sample_size */
    fmp4_u32(b, 0);                    /* default_sample_flags */
    fmp4_box_end(b, b_trex);
    fmp4_box_end(b, b_mvex);

    fmp4_box_end(b, b_moov);

    return b->err ? 1 : 0;
}

static int fmp4_flush_fragment(aac_enc *aac)
{
    fmp4_state *st = aac->fmp4;
    fmp4_buf moof = {0};
    size_t box, mfhd, traf, tfhd, tfdt, trun, data_off_pos;
    uint32_t data_offset;
    int i;

    if (st == NULL || st->nsamples <= 0) {
        return 0;
    }

    box = fmp4_box_begin(&moof, "moof");

    mfhd = fmp4_box_begin(&moof, "mfhd");
    fmp4_u32(&moof, 0);
    fmp4_u32(&moof, st->seq++);
    fmp4_box_end(&moof, mfhd);

    traf = fmp4_box_begin(&moof, "traf");

    tfhd = fmp4_box_begin(&moof, "tfhd");
    fmp4_u32(&moof, 0x00020000); /* version 0, default-base-is-moof */
    fmp4_u32(&moof, 1);
    fmp4_box_end(&moof, tfhd);

    tfdt = fmp4_box_begin(&moof, "tfdt");
    fmp4_u32(&moof, 0x01000000); /* version 1, flags 0 */
    fmp4_u64(&moof, st->next_bt);
    fmp4_box_end(&moof, tfdt);

    trun = fmp4_box_begin(&moof, "trun");
    fmp4_u32(&moof, 0x00000701); /* data-offset, sample-duration, sample-size, sample-flags */
    fmp4_u32(&moof, (uint32_t)st->nsamples);
    data_off_pos = moof.len;
    fmp4_u32(&moof, 0); /* patched below */
    for (i = 0; i < st->nsamples; i++) {
        fmp4_u32(&moof, st->samples[i].dur);
        fmp4_u32(&moof, st->samples[i].size);
        fmp4_u32(&moof, st->samples[i].flags);
    }
    fmp4_box_end(&moof, trun);

    fmp4_box_end(&moof, traf);
    fmp4_box_end(&moof, box);

    if (!moof.err && moof.data != NULL) {
        data_offset = (uint32_t)moof.len + 8;
        moof.data[data_off_pos + 0] = (unsigned char)(data_offset >> 24);
        moof.data[data_off_pos + 1] = (unsigned char)(data_offset >> 16);
        moof.data[data_off_pos + 2] = (unsigned char)(data_offset >> 8);
        moof.data[data_off_pos + 3] = (unsigned char)data_offset;
    }

    if (moof.err) {
        free(moof.data);
        return 1;
    }

    fmp4_put(&st->out, moof.data, moof.len);
    fmp4_u32(&st->out, (uint32_t)(8 + st->frag_len));
    fmp4_put(&st->out, "mdat", 4);
    fmp4_put(&st->out, st->frag, st->frag_len);

    free(moof.data);

    st->next_bt += st->frag_dur;
    st->frag_len = 0;
    st->nsamples = 0;
    st->frag_dur = 0;

    return st->out.err ? 1 : 0;
}

static int fmp4_add_au(aac_enc *aac, const unsigned char *au, int len, uint32_t dur, int sync_type)
{
    fmp4_state *st = aac->fmp4;
    uint32_t sflags;
    int is_sync, ipf;

    if (st == NULL || au == NULL || len <= 0) {
        return 0;
    }

    if (dur == 0) {
        dur = st->frame_len;
    }
    is_sync = (sync_type != 0);
    /* Prefer Immediate Playout Frames as segment boundaries. */
    ipf = (sync_type == (int)IIS_XHEAACENC_SYNCFRAME_IMMEDIATE_PLAY_OUT_FRAME ||
           sync_type == (int)IIS_XHEAACENC_SYNCFRAME_STREAM_MUX_CONFIG_IPF);

    {
        int recording = (aac->mp4_mode && !aac->live_mp4);
        int do_flush = 0;
        if (st->nsamples > 0 && is_sync) {
            if (recording) {
                /* Recordings: about one second per fragment, hard cap at two
                   seconds even if the encoder emits no sync frames. */
                if (st->frag_dur >= st->timescale || st->frag_dur >= st->timescale * 2) {
                    do_flush = 1;
                }
            }
            else if ((ipf && st->frag_dur >= (st->timescale * 3) / 2) ||
                     (st->frag_dur >= st->timescale * 3)) {
                do_flush = 1;
            }
        }
        else if (st->nsamples > 0 && recording && st->frag_dur >= st->timescale * 2) {
            do_flush = 1;
        }
        if (do_flush && fmp4_flush_fragment(aac) != 0) {
            return 1;
        }
    }

    if (st->nsamples >= st->cap_samples) {
        int ncap = st->cap_samples > 0 ? st->cap_samples * 2 : 64;
        fmp4_sample *ns = (fmp4_sample *)realloc(st->samples, (size_t)ncap * sizeof(fmp4_sample));
        if (ns == NULL) {
            return 1;
        }
        st->samples = ns;
        st->cap_samples = ncap;
    }
    if (st->frag_len + (size_t)len > st->frag_cap) {
        size_t ncap = st->frag_cap > 0 ? st->frag_cap : 8192;
        while (ncap < st->frag_len + (size_t)len) {
            ncap *= 2;
        }
        unsigned char *nf = (unsigned char *)realloc(st->frag, ncap);
        if (nf == NULL) {
            return 1;
        }
        st->frag = nf;
        st->frag_cap = ncap;
    }
    memcpy(st->frag + st->frag_len, au, (size_t)len);
    st->frag_len += (size_t)len;

    sflags = is_sync ? 0x02000000u : 0x01010000u;
    st->samples[st->nsamples].dur = dur;
    st->samples[st->nsamples].size = (uint32_t)len;
    st->samples[st->nsamples].flags = sflags;
    st->nsamples++;
    st->frag_dur += dur;
    return 0;
}

static int fmp4_drain(aac_enc *aac, char *enc_buf, int enc_buf_size)
{
    fmp4_state *st = aac->fmp4;
    size_t avail, n;

    if (st == NULL || enc_buf == NULL || enc_buf_size <= 0) {
        return 0;
    }
    avail = st->out.len - st->out_pos;
    if (avail == 0) {
        return 0;
    }
    n = avail < (size_t)enc_buf_size ? avail : (size_t)enc_buf_size;
    memcpy(enc_buf, st->out.data + st->out_pos, n);
    st->out_pos += n;
    if (st->out_pos >= st->out.len) {
        st->out.len = 0;
        st->out_pos = 0;
    }
    return (int)n;
}

static int fmp4_init(aac_enc *aac)
{
    fmp4_state *st;

    if (aac->asc_len <= 0 || aac->info.frameLength <= 0) {
        return 1;
    }
    st = (fmp4_state *)calloc(1, sizeof(fmp4_state));
    if (st == NULL) {
        return 1;
    }
    st->timescale = fmp4_output_samplerate(aac);
    st->frame_len = (uint32_t)aac->info.frameLength;
    st->seq = 1;
    st->next_bt = 0;
    aac->fmp4 = st;
    if (fmp4_build_init(aac) != 0) {
        fmp4_free_state(st);
        aac->fmp4 = NULL;
        return 1;
    }
    return 0;
}

/* Prepare the fMP4 muxer for a new source connection (manual stream restart
 * or automatic reconnect). Every new PUT/SOURCE body must start with its own
 * init segment (ftyp+moov); the encoder only builds it once at init and the
 * first connection drains it from the output buffer. Rebuild it here in front
 * of the next fragments. Pending samples in st->frag are kept and emitted with
 * the next complete fragment; only unsent bytes from the previous connection
 * are discarded. */
int aac_enc_stream_begin(aac_enc *aac)
{
    fmp4_state *st;

    if (aac == NULL || !aac->mp4_mode || aac->raw_au_mode) {
        return 0;
    }
    st = aac->fmp4;
    if (st == NULL) {
        return 1;
    }
    st->out.len = 0;
    st->out_pos = 0;
    return fmp4_build_init(aac);
}

/* Flush the pending media fragment (if requested) and append everything
 * buffered in st->out to the recording file, then fflush() the file so an
 * aborted recording or a copy of the active file stays playable. */
static int fmp4_write_out(aac_enc *aac, FILE *file, int flush_pending)
{
    fmp4_state *st = aac->fmp4;
    size_t avail;

    if (st == NULL || file == NULL) {
        return 1;
    }
    if (flush_pending && st->nsamples > 0) {
        if (fmp4_flush_fragment(aac) != 0) {
            return 1;
        }
    }
    avail = st->out.len - st->out_pos;
    if (avail > 0) {
        if (fwrite(st->out.data + st->out_pos, 1, avail, file) != avail) {
            return 1;
        }
        st->out.len = 0;
        st->out_pos = 0;
    }
    if (fflush(file) != 0) {
        return 1;
    }
    return 0;
}

int aac_enc_record_header(aac_enc *aac, FILE *file)
{
    fmp4_state *st;

    if (aac == NULL || file == NULL || aac->mp4_mode == 0 || aac->mp4_started || aac->raw_au_mode) {
        return 0;
    }
    if (aac->fmp4 == NULL) {
        if (fmp4_init(aac) != 0) {
            return 1;
        }
    }
    st = aac->fmp4;
    if (st->out.len == 0) {
        /* init segment was drained already (should not happen for recordings) */
        if (fmp4_build_init(aac) != 0) {
            return 1;
        }
    }
    if (fmp4_write_out(aac, file, 0) != 0) {
        return 1;
    }
    aac->mp4_started = 1;
    return 0;
}

static int xhe_enc_init(aac_enc *aac)
{
    IIS_XHEAACENC_CONFIG_INSTANCE_HANDLE config = NULL;
    IIS_XHEAACENC_INSTANCE_HANDLE handle = NULL;
    IIS_XHEAACENC_RETURN_CODE rc;
    IIS_XHEAACENC_CHANNELCONFIG channel_config;
    IIS_XHEAACENC_BITRATEMODE bitrate_mode;
    int frame_samples = 0;
    char info_buf[256];

    // do not free a possibly inherited pointer here: aac_enc_init() is also
    // called on temporary copies of an active encoder for testing settings
    aac->xhe_pcm = NULL;
    aac->xhe_pcm_len = 0;
    aac->xhe_pcm_cap = 0;
    aac->mp4_started = 0;
    aac->asc_len = 0;
    aac->raw_transport = 0;
    aac->fmp4 = NULL;
    aac->out_samplerate = 0;
    if (aac->live_mp4 || aac->raw_au_mode) {
        aac->mp4_mode = 1;
    }

    channel_config = (aac->channel == 1) ? IIS_XHEAACENC_CHANNELCONFIG_MONO : IIS_XHEAACENC_CHANNELCONFIG_STEREO;

    if ((rc = xheConfigOpen_butt(&config, aac->samplerate, channel_config)) != IIS_XHEAACENC_NO_ERROR) {
        snprintf(info_buf, sizeof(info_buf), "xHE-AAC: unable to open config (%d)", rc);
        print_info(info_buf, 1);
        return 1;
    }

    if (aac->bitrate_mode == 1) { // VBR: the CBR bitrate is ignored
        int lvl = aac->vbr_level;
        if (lvl < 0 || lvl > 6) {
            lvl = 5;
        }
        bitrate_mode = (lvl == 0) ? IIS_XHEAACENC_BITRATEMODE_AAC_VBR0 : (IIS_XHEAACENC_BITRATEMODE)lvl;
    }
    else {
        bitrate_mode = IIS_XHEAACENC_BITRATEMODE_CBR;
        if ((rc = xheConfigAddInt_butt(config, IIS_XHEAACENC_PARAMETER_BITRATE, aac->bitrate * 1000)) != IIS_XHEAACENC_NO_ERROR) {
            snprintf(info_buf, sizeof(info_buf), "xHE-AAC: unable to set bitrate (%d)", rc);
            print_info(info_buf, 1);
            xheConfigDelete_butt(config);
            return 1;
        }
    }

    if ((rc = xheConfigAddInt_butt(config, IIS_XHEAACENC_PARAMETER_BITRATEMODE, (int)bitrate_mode)) != IIS_XHEAACENC_NO_ERROR ||
        (rc = xheConfigAddInt_butt(config, IIS_XHEAACENC_PARAMETER_AOT, IIS_XHEAACENC_AOT_USAC)) != IIS_XHEAACENC_NO_ERROR ||
        (rc = xheConfigAddInt_butt(config, IIS_XHEAACENC_PARAMETER_TRANSPORTFORMAT,
                                   aac->mp4_mode ? IIS_XHEAACENC_TRANSPORTFORMAT_RAW : IIS_XHEAACENC_TRANSPORTFORMAT_LATMLOAS)) != IIS_XHEAACENC_NO_ERROR ||
        (rc = xheConfigAddInt_butt(config, IIS_XHEAACENC_PARAMETER_RAP_OCCURRENCE, IIS_XHEAACENC_RAP_OCCURRENCE_CONSTANT_INTERVAL)) != IIS_XHEAACENC_NO_ERROR ||
        (rc = xheConfigAddInt_butt(config, IIS_XHEAACENC_PARAMETER_RAP_INTERVAL_MS, 1000)) != IIS_XHEAACENC_NO_ERROR ||
        (rc = xheConfigAddFloat_butt(config, IIS_XHEAACENC_PARAMETER_LIVE_LOUDNESS_LEVEL, -24.0f)) != IIS_XHEAACENC_NO_ERROR) {
        snprintf(info_buf, sizeof(info_buf), "xHE-AAC: unable to set params (%d)", rc);
        print_info(info_buf, 1);
        xheConfigDelete_butt(config);
        return 1;
    }
    /* The stream id is part of the parameter set for both LATM/LOAS and RAW
       transport (the reference encoder accepts it for RAW as well). */
    if ((rc = xheConfigAddInt_butt(config, IIS_XHEAACENC_PARAMETER_STREAMID, 0)) != IIS_XHEAACENC_NO_ERROR) {
        snprintf(info_buf, sizeof(info_buf), "xHE-AAC: unable to set stream id (%d)", rc);
        print_info(info_buf, 1);
        xheConfigDelete_butt(config);
        return 1;
    }

    if ((rc = xheConfigFinalize_butt(config)) >= IIS_XHEAACENC_ERROR_FIRST) {
        snprintf(info_buf, sizeof(info_buf), "xHE-AAC: unable to finalize config (%d)", rc);
        print_info(info_buf, 1);
        xheConfigDelete_butt(config);
        return 1;
    }

    if ((rc = xheOpen_butt(&handle, config)) != IIS_XHEAACENC_NO_ERROR) {
        snprintf(info_buf, sizeof(info_buf), "xHE-AAC: unable to open encoder (%d)", rc);
        print_info(info_buf, 1);
        xheConfigDelete_butt(config);
        return 1;
    }

    if ((rc = xheGetParam_butt(handle, IIS_XHEAACENC_PARAMETER_FRAMESAMPLES, IIS_XHEAACENC_PARAM_INT, &frame_samples, sizeof(frame_samples))) != IIS_XHEAACENC_NO_ERROR) {
        snprintf(info_buf, sizeof(info_buf), "xHE-AAC: unable to get frame size (%d)", rc);
        print_info(info_buf, 1);
        xheConfigDelete_butt(config);
        xheDelete_butt(handle);
        return 1;
    }

    xheConfigDelete_butt(config);

    /* The xHE-AAC encoder may output at a different rate than the PCM input
       rate (for example 32 kHz in -> 48 kHz out). Ask the encoder for the
       actual decoded sample rate and use it for the fMP4 timescale. */
    {
        int out_sr = 0;
        if (xheGetParam_butt(handle, IIS_XHEAACENC_PARAMETER_OUTSAMPLERATE, IIS_XHEAACENC_PARAM_INT, &out_sr, sizeof(out_sr)) == IIS_XHEAACENC_NO_ERROR && out_sr > 0) {
            aac->out_samplerate = out_sr;
        }
        else {
            aac->out_samplerate = aac->samplerate;
        }
    }

    if (aac->mp4_mode) {
        IIS_XHEAACENC_ASCINFO asc_info;
        memset(&asc_info, 0, sizeof(asc_info));
        rc = (xheGetAscInfo_butt != NULL) ? xheGetAscInfo_butt(handle, &asc_info) : IIS_XHEAACENC_ERROR_INVALID_PARAM;
        if (rc == IIS_XHEAACENC_NO_ERROR && asc_info.ascSizeBits > 0) {
            int n = (int)((asc_info.ascSizeBits + 7) / 8);
            if (n > (int)sizeof(aac->asc)) {
                n = (int)sizeof(aac->asc);
            }
            memcpy(aac->asc, asc_info.ascBuffer, (size_t)n);
            aac->asc_len = n;
        }
        if (aac->asc_len == 0) {
            snprintf(info_buf, sizeof(info_buf), "xHE-AAC: unable to get ASC info (%d)", rc);
            print_info(info_buf, 1);
            xheDelete_butt(handle);
            return 1;
        }
        aac->raw_transport = 1;
    }

    aac->xhe_handle = (void *)handle;
    aac->info.frameLength = frame_samples;
    if (aac->mp4_mode && !aac->raw_au_mode && fmp4_init(aac) != 0) {
        print_info("xHE-AAC: unable to initialize fMP4 muxer", 1);
        xheDelete_butt(handle);
        aac->xhe_handle = NULL;
        return 1;
    }
    aac->state = AAC_READY;

    return 0;
}

static int aac_asc_rate_index(int rate)
{
    static const int tab[13] = {96000, 88200, 64000, 48000, 44100, 32000, 24000,
                                22050, 16000, 12000, 11025, 8000, 7350};
    int i;
    for (i = 0; i < 13; i++) {
        if (tab[i] == rate)
            return i;
    }
    return -1;
}

/* Builds an explicit HE-AAC (AOT 5) / HE-AACv2 (AOT 29) AudioSpecificConfig.
   FDK's info.confBuf in ADTS transport only holds the core (LC) config; for
   Icecast's HLS/DASH fMP4 remux the explicit SBR/PS signalling is needed. */
static int aac_make_sbr_asc(aac_enc *aac, int aot, unsigned char *out, int out_size)
{
    int out_idx = aac_asc_rate_index(aac->samplerate);
    int core_idx = aac_asc_rate_index(aac->samplerate / 2);
    int chan = (aot == 29) ? 1 : aac->channel;
    unsigned int bits = 0;
    int nb = 0;
    int i;

    if (out_size < 4 || out_idx < 0 || core_idx < 0)
        return 0;
#define AAC_PUT_BITS(v, n) do { bits = (bits << (n)) | (unsigned int)((v) & ((1u << (n)) - 1u)); nb += (n); } while (0)
    AAC_PUT_BITS((unsigned)aot, 5);
    AAC_PUT_BITS((unsigned)core_idx, 4);
    AAC_PUT_BITS((unsigned)chan, 4);
    AAC_PUT_BITS((unsigned)out_idx, 4);
    AAC_PUT_BITS(2u, 5);   /* core audio object type: AAC-LC */
    AAC_PUT_BITS(0u, 3);   /* frameLengthFlag=0, dependsOnCoreCoder=0, extensionFlag=0 */
    while (nb < 32) {
        AAC_PUT_BITS(0u, 1);
    }
#undef AAC_PUT_BITS
    for (i = 0; i < 4; i++)
        out[i] = (unsigned char)((bits >> (24 - i * 8)) & 0xff);
    return 4;
}

int aac_enc_init(aac_enc *aac)
{
    int rc;
    int aot;
    int vbr_mode = 0;
    char info_buf[256];

    /* xHE-AAC is the dominant AAC profile in this build: Auto prefers the
       xHE encoder whenever libfdk-xhe-aac-0.dll is available. */
    if (aac->profile == CHOICE_AAC_PROFILE_XHE ||
        (aac->profile == CHOICE_AAC_PROFILE_AUTO && g_xhe_lib_available != 0)) {
        if (g_xhe_lib_available == 0) {
            snprintf(info_buf, sizeof(info_buf), "libfdk-xhe-aac-0.dll not loaded");
            print_info(info_buf, 1);
            return 1;
        }
        aac->handle = NULL;
        aac->xhe_handle = NULL;
        return xhe_enc_init(aac);
    }

    if (g_aac_lib_available == 0) {
        snprintf(info_buf, sizeof(info_buf), "libfdk-aac-2.dll not loaded");
        print_info(info_buf, 1);
        return 1;
    }

    aac->handle = NULL;
    aac->xhe_handle = NULL;
    aac->xhe_pcm = NULL;
    aac->xhe_pcm_len = 0;
    aac->xhe_pcm_cap = 0;
    aac->mp4_started = 0;
    aac->asc_len = 0;
    aac->raw_transport = 0;
    aac->fmp4 = NULL;
    /* mp4_mode is honoured by every AAC profile now; a live stream always
       uses the fragmented MP4 container. */
    if (aac->live_mp4 || aac->raw_au_mode) {
        aac->mp4_mode = 1;
    }

    switch (aac->profile) {
    case 0: // Auto select profile
        if (aac->bitrate < 48) {
            if (aac->channel == 1) {
                aot = 5; // AAC+v1 (HE-AAC v2 requires stereo)
                vbr_mode = 2;
            }
            else {
                aot = 29; // AAC+v2
                vbr_mode = 1;
            }
        }
        else if (aac->bitrate >= 96) {
            aot = 2; // AAC-LC
            vbr_mode = 4;
        }
        else {
            aot = 5; // AAC+v1
            vbr_mode = 2;
        }
        break;
    case 1:
        aot = 2;
        vbr_mode = 4;
        break;
    case 2:
        aot = 5;
        vbr_mode = 2;
        break;
    case 3:
        aot = 29;
        vbr_mode = 1;
        break;
    default:
        aot = 5;
        vbr_mode = 2;
        break;
    }

    /* Parametric Stereo (HE-AAC v2) can only encode a stereo input pair. */
    if (aot == 29 && aac->channel == 1) {
        print_info("HE-AAC v2 (AAC+) requires Stereo.\nSwitch the channel mode to Stereo or choose HE-AAC v1, AAC-LC or xHE-AAC.", 1);
        return 1;
    }

    aac->out_samplerate = aac->samplerate;
    aacEncOpen_butt(&aac->handle, 0, aac->channel);
    aacEncoder_SetParam_butt(aac->handle, AACENC_AOT, aot);
    aacEncoder_SetParam_butt(aac->handle, AACENC_SAMPLERATE, aac->samplerate);
    aacEncoder_SetParam_butt(aac->handle, AACENC_CHANNELMODE, aac->channel);
    aacEncoder_SetParam_butt(aac->handle, AACENC_CHANNELORDER, 1);
    aacEncoder_SetParam_butt(aac->handle, AACENC_BITRATE, aac->bitrate * 1000);
    aacEncoder_SetParam_butt(aac->handle, AACENC_TRANSMUX, aac->mp4_mode ? TT_MP4_RAW : TT_MP4_ADTS);
    aacEncoder_SetParam_butt(aac->handle, AACENC_AFTERBURNER, aac->afterburner);

    if (aac->bitrate_mode == 1) { // VBR: the CBR bitrate is ignored
        /* The legacy AAC encoder only knows VBR_1..VBR_5 (VBR0/VBR6 are clamped) */
        int lvl = aac->vbr_level;
        if (lvl < 1) {
            lvl = 1;
        }
        if (lvl > 5) {
            lvl = 5;
        }
        vbr_mode = lvl;
        aacEncoder_SetParam_butt(aac->handle, AACENC_BITRATEMODE, vbr_mode);
    }

    if ((rc = aacEncEncode_butt(aac->handle, NULL, NULL, NULL, NULL)) != AACENC_OK) {
        snprintf(info_buf, sizeof(info_buf), "unable to init aac params %d", rc);
        print_info(info_buf, 1);
        return 1;
    }

    memset(&aac->info, 0, sizeof(aac->info));
    aacEncInfo_butt(aac->handle, &aac->info);
    /* Keep the AudioSpecificConfig for every transport: legacy ADTS uses it
       as metadata for Icecast's fMP4 HLS/DASH remuxer.  For HE-AAC/HE-AACv2
       in ADTS transport FDK only reports the core config, so build the
       explicit SBR/PS AudioSpecificConfig here. */
    aac->asc_len = 0;
    if (!aac->mp4_mode && (aot == 5 || aot == 29)) {
        aac->asc_len = aac_make_sbr_asc(aac, aot, aac->asc, (int)sizeof(aac->asc));
    }
    if (aac->asc_len == 0 && aac->info.confSize > 0 &&
        aac->info.confSize <= (int)sizeof(aac->asc)) {
        memcpy(aac->asc, aac->info.confBuf, (size_t)aac->info.confSize);
        aac->asc_len = aac->info.confSize;
    }

    if (aac->mp4_mode) {
        /* RAW transport: the AudioSpecificConfig from aacEncInfo is put into
           the esds box of the fMP4 initialisation segment. */
        if (aac->info.confSize <= 0 || aac->info.confSize > (int)sizeof(aac->asc) ||
            aac->info.frameLength <= 0) {
            snprintf(info_buf, sizeof(info_buf), "AAC: unable to read AudioSpecificConfig (%d/%d)",
                     aac->info.confSize, aac->info.frameLength);
            print_info(info_buf, 1);
            aacEncClose_butt(&aac->handle);
            aac->handle = NULL;
            return 1;
        }
        memcpy(aac->asc, aac->info.confBuf, (size_t)aac->info.confSize);
        aac->asc_len = aac->info.confSize;
        aac->raw_transport = 1;
        if (!aac->raw_au_mode && fmp4_init(aac) != 0) {
            print_info("AAC: unable to initialize fMP4 muxer", 1);
            aacEncClose_butt(&aac->handle);
            aac->handle = NULL;
            return 1;
        }
    }

    /*
    printf("AAC profile: %d (aot: %d)\n", aac->profile, aot);
    printf("AAC afterburner: %d\n", aac->afterburner);
    printf("AAC bitrate_mode: %d (vbr: %d)\n\n", aac->bitrate_mode, vbr_mode);
    */
    // printf("AAC bitrate: %d\n", aac->bitrate);

    return 0;
}

int aac_enc_reinit(aac_enc *aac)
{
    if (g_aac_lib_available == 0 && g_xhe_lib_available == 0) {
        char info_buf[256];
        snprintf(info_buf, sizeof(info_buf), "libfdk-aac-2.dll not loaded");
        print_info(info_buf, 1);
        return 1;
    }

    if (aac != NULL) {
        aac_enc_close(aac);
        return aac_enc_init(aac);
    }
    return 1;
}

void aac_enc_close(aac_enc *aac)
{
    if (g_aac_lib_available == 0 && g_xhe_lib_available == 0) {
        char info_buf[256];
        snprintf(info_buf, sizeof(info_buf), "libfdk-aac-2.dll not loaded");
        print_info(info_buf, 1);
        return;
    }

    while (aac->state == AAC_BUSY) {
        ;
    }

    aac_raw_queue_clear(aac);
    fmp4_free_state(aac->fmp4);
    aac->fmp4 = NULL;

    if (aac->xhe_handle != NULL) {
        if (g_xhe_lib_available != 0) {
            xheDelete_butt((IIS_XHEAACENC_INSTANCE_HANDLE)aac->xhe_handle);
        }
        aac->xhe_handle = NULL;
    }
    xhe_pcm_reset(aac);
    aac->mp4_started = 0;

    if (aac->handle != NULL) {
        if (g_aac_lib_available != 0) {
            aacEncClose_butt(&aac->handle);
        }
        aac->handle = NULL;
    }
}

static void aac_write_raw(FILE *file, const unsigned char *buf, int len, const char *what)
{
    char *write_error_msg = NULL;
    int wret;

    if (len <= 0) {
        return;
    }
    wret = safe_fwrite((char *)buf, sizeof(char), (size_t)len, file, &write_error_msg);
    if (wret == -1) {
        char error_msg[1024];
        snprintf(error_msg, sizeof(error_msg), "Error flushing %s data: %s", what,
                 write_error_msg != NULL ? write_error_msg : "write error");
        print_info(error_msg, 1);
        free(write_error_msg);
    }
}

int aac_enc_encode(aac_enc *aac, float *pcm_float, char *enc_buf, int frames, int enc_buf_size)
{
    if (aac->xhe_handle != NULL) {
        IIS_XHEAACENC_RETURN_CODE rc;
        IIS_XHEAACENC_AUINFO au_info;
        IIS_XHEAACENC_INSTANCE_HANDLE handle = (IIS_XHEAACENC_INSTANCE_HANDLE)aac->xhe_handle;
        char info_buf[256];
        int total_in = frames * aac->channel;
        int produced = 0;
        int mux = (aac->mp4_mode && aac->raw_transport && aac->fmp4 != NULL);
        int raw = aac->raw_au_mode;
        unsigned char au_tmp[32768];

        if (frames <= 0) {
            return mux ? fmp4_drain(aac, enc_buf, enc_buf_size) : 0;
        }

        if (xhe_pcm_reserve(aac, aac->xhe_pcm_len + total_in) != 0) {
            return mux ? fmp4_drain(aac, enc_buf, enc_buf_size) : 0;
        }
        memcpy(aac->xhe_pcm + aac->xhe_pcm_len, pcm_float, (size_t)total_in * sizeof(float));
        aac->xhe_pcm_len += total_in;

        // xHE-AAC asks for a (usually constant, but initially larger) number
        // of input samples per access unit via PARAMETER_SAMPLES_NEXT.
        for (;;) {
            int needed = 0;
            int out_bytes = 0;
            unsigned char *out_dst;
            int out_cap;

            rc = xheGetParam_butt(handle, IIS_XHEAACENC_PARAMETER_SAMPLES_NEXT, IIS_XHEAACENC_PARAM_INT, &needed, sizeof(needed));
            if (rc != IIS_XHEAACENC_NO_ERROR || needed <= 0) {
                break;
            }
            if (aac->xhe_pcm_len < needed) {
                break;
            }
            if (mux || raw) {
                out_dst = au_tmp;
                out_cap = (int)sizeof(au_tmp);
            }
            else {
                // keep enough room for at least one access unit in the output buffer
                if (enc_buf_size - produced < 16384) {
                    break;
                }
                out_dst = (unsigned char *)enc_buf + produced;
                out_cap = enc_buf_size - produced;
            }

            memset(&au_info, 0, sizeof(au_info));
            rc = xheEncodeFrame_butt(handle, aac->xhe_pcm, needed,
                                     out_dst, &out_bytes,
                                     (unsigned int)out_cap, &au_info);
            if (rc != IIS_XHEAACENC_NO_ERROR) {
                snprintf(info_buf, sizeof(info_buf), "xHE-AAC encode error: %d", rc);
                print_info(info_buf, 1);
                break;
            }

            if (mux || raw) {
                if (out_bytes > 0) {
                    uint32_t dur = (au_info.auSamplesValid > 0) ? au_info.auSamplesValid :
                                   (uint32_t)(aac->info.frameLength > 0 ? aac->info.frameLength : (needed / aac->channel));
                    if (raw) {
                        aac_raw_queue_push(aac, au_tmp, out_bytes, dur, (int)au_info.isSyncFrame);
                    }
                    else if (fmp4_add_au(aac, au_tmp, out_bytes, dur, (int)au_info.isSyncFrame) != 0) {
                        print_info("xHE-AAC: out of memory while muxing fMP4", 1);
                        break;
                    }
                }
            }
            else {
                produced += out_bytes;
            }

            if (needed < aac->xhe_pcm_len) {
                memmove(aac->xhe_pcm, aac->xhe_pcm + needed, (size_t)(aac->xhe_pcm_len - needed) * sizeof(float));
            }
            aac->xhe_pcm_len -= needed;
        }

        if (mux) {
            return fmp4_drain(aac, enc_buf, enc_buf_size);
        }
        return raw ? 0 : produced;
    }

    if (g_aac_lib_available == 0) {
        char info_buf[256];
        snprintf(info_buf, sizeof(info_buf), "libfdk-aac-2.dll not loaded");
        print_info(info_buf, 1);
        return 0;
    }

    AACENC_BufDesc in_buf = {0};
    AACENC_BufDesc out_buf = {0};
    AACENC_InArgs in_args = {0};
    AACENC_OutArgs out_args = {0};
    AACENC_ERROR enc_rc;

    int in_identifier = IN_AUDIO_DATA;
    int in_size, in_elem_size;
    int out_identifier = OUT_BITSTREAM_DATA;
    int out_size, out_elem_size;
    void *in_ptr, *out_ptr;
    int32_t *pcm_int32;
    int mux = (aac->mp4_mode && aac->raw_transport && aac->fmp4 != NULL);
    int raw = aac->raw_au_mode;
    unsigned char au_tmp[32768];

    if (frames == 0 || aac->handle == NULL) {
        return 0;
    }

    in_size = frames * sizeof(int32_t) * aac->channel;
    in_elem_size = sizeof(int32_t);

    pcm_int32 = (int32_t *)pcm_float;
    in_ptr = pcm_int32;
    in_args.numInSamples = frames * aac->channel;
    in_buf.numBufs = 1;
    in_buf.bufs = &in_ptr;
    in_buf.bufferIdentifiers = &in_identifier;
    in_buf.bufSizes = &in_size;
    in_buf.bufElSizes = &in_elem_size;

    out_ptr = (mux || raw) ? (void *)au_tmp : (void *)enc_buf;
    out_size = (mux || raw) ? (int)sizeof(au_tmp) : enc_buf_size;
    out_elem_size = 1;
    out_buf.numBufs = 1;
    out_buf.bufs = &out_ptr;
    out_buf.bufferIdentifiers = &out_identifier;
    out_buf.bufSizes = &out_size;
    out_buf.bufElSizes = &out_elem_size;

    aac->state = AAC_BUSY;

    // Convert from float to int32
    for (int i = 0; i < frames * aac->channel; i++) {
        if (pcm_float[i] > 0) {
            pcm_int32[i] = (int32_t)round(fmin(pcm_float[i] * INT32_MAX, INT32_MAX));
        }
        else {
            pcm_int32[i] = (int32_t)round(fmax(-pcm_float[i] * INT32_MIN, INT32_MIN));
        }
    }

    enc_rc = aacEncEncode_butt(aac->handle, &in_buf, &out_buf, &in_args, &out_args);
    aac->state = AAC_READY;
    if (enc_rc != AACENC_OK) {
        return 0;
    }

    if (raw) {
        if (out_args.numOutBytes > 0) {
            uint32_t dur = aac->info.frameLength > 0 ? (uint32_t)aac->info.frameLength : (uint32_t)frames;
            aac_raw_queue_push(aac, au_tmp, out_args.numOutBytes, dur, 1);
        }
        return 0;
    }
    if (!mux) {
        return out_args.numOutBytes;
    }
    if (out_args.numOutBytes > 0) {
        uint32_t dur = aac->info.frameLength > 0 ? (uint32_t)aac->info.frameLength : (uint32_t)frames;
        /* Legacy AAC access units carry no explicit sync flag; every AU is
           an independent access point and may be used as a segment boundary. */
        if (fmp4_add_au(aac, au_tmp, out_args.numOutBytes, dur, 1) != 0) {
            return 0;
        }
    }
    return fmp4_drain(aac, enc_buf, enc_buf_size);
}

int aac_enc_flush_file(aac_enc *aac, FILE *file)
{
    AACENC_BufDesc in_buf = {0};
    AACENC_BufDesc out_buf = {0};
    AACENC_InArgs in_args = {0};
    AACENC_OutArgs out_args = {0};

    int ret;
    int in_identifier = IN_AUDIO_DATA;
    int in_size, in_elem_size;
    int out_identifier = OUT_BITSTREAM_DATA;
    int out_size, out_elem_size;
    void *out_ptr;
    char enc_buf[8192];
    int32_t dummy_buf[1] = {0};
    int mux = (aac->mp4_mode && aac->raw_transport && aac->fmp4 != NULL);

    if (aac->xhe_handle != NULL) {
        IIS_XHEAACENC_RETURN_CODE rc;
        IIS_XHEAACENC_ENCODER_STATE state;
        IIS_XHEAACENC_AUINFO au_info;
        IIS_XHEAACENC_INSTANCE_HANDLE handle = (IIS_XHEAACENC_INSTANCE_HANDLE)aac->xhe_handle;
        int out_bytes = 0;
        unsigned char xhe_out_buf[20480];
        int guard = 0;

        aac->state = AAC_BUSY;

        // feed the remaining buffered samples (partial frame) first
        if (aac->xhe_pcm_len > 0) {
            int feed = aac->xhe_pcm_len;
            out_bytes = 0;
            memset(&au_info, 0, sizeof(au_info));
            rc = xheEncodeFrame_butt(handle, aac->xhe_pcm, feed,
                                     xhe_out_buf, &out_bytes, sizeof(xhe_out_buf), &au_info);
            aac->xhe_pcm_len = 0;
            if (rc != IIS_XHEAACENC_NO_ERROR) {
                printf("xHE-AAC flushing error: %d\n", rc);
                aac->state = AAC_READY;
                return 1;
            }
            if (out_bytes > 0) {
                uint32_t dur = (au_info.auSamplesValid > 0) ? au_info.auSamplesValid :
                               (uint32_t)(aac->info.frameLength > 0 ? aac->info.frameLength : (feed / aac->channel));
                if (aac->raw_au_mode) {
                    aac_raw_queue_push(aac, xhe_out_buf, out_bytes, dur, (int)au_info.isSyncFrame);
                }
                else if (mux) {
                    if (fmp4_add_au(aac, xhe_out_buf, out_bytes, dur, (int)au_info.isSyncFrame) != 0) {
                        aac->state = AAC_READY;
                        return 1;
                    }
                }
                else {
                    aac_write_raw(file, xhe_out_buf, out_bytes, "xHE-AAC");
                }
            }
        }

        for (;;) {
            out_bytes = 0;
            memset(&au_info, 0, sizeof(au_info));
            rc = xheEncodeFrame_butt(handle, NULL, 0,
                                     xhe_out_buf, &out_bytes, sizeof(xhe_out_buf), &au_info);
            if (rc != IIS_XHEAACENC_NO_ERROR) {
                printf("xHE-AAC flushing error: %d\n", rc);
                aac->state = AAC_READY;
                return 1;
            }

            if (out_bytes > 0) {
                uint32_t dur = (au_info.auSamplesValid > 0) ? au_info.auSamplesValid :
                               (uint32_t)(aac->info.frameLength > 0 ? (uint32_t)aac->info.frameLength : 1024u);
                if (aac->raw_au_mode) {
                    aac_raw_queue_push(aac, xhe_out_buf, out_bytes, dur, (int)au_info.isSyncFrame);
                }
                else if (mux) {
                    if (fmp4_add_au(aac, xhe_out_buf, out_bytes, dur, (int)au_info.isSyncFrame) != 0) {
                        aac->state = AAC_READY;
                        return 1;
                    }
                }
                else {
                    aac_write_raw(file, xhe_out_buf, out_bytes, "xHE-AAC");
                }
            }

            if (xheGetEncoderState_butt(handle, &state) != IIS_XHEAACENC_NO_ERROR) {
                aac->state = AAC_READY;
                return 1;
            }
            if (state == IIS_XHEAACENC_ENCODER_STATE_READY_TO_CLOSE) {
                break;
            }
            if (++guard > 100000) {
                break;
            }
        }
        if (mux) {
            if (fmp4_write_out(aac, file, 1) != 0) {
                print_info("xHE-AAC: unable to write MP4 trailer", 1);
                aac->state = AAC_READY;
                return 1;
            }
        }
        else if (!aac->raw_au_mode) {
            fflush(file);
        }
        aac->state = AAC_READY;
        return 0;
    }

    if (aac->handle == NULL) {
        printf("handle == NULL");
        return 1;
    }

    in_size = 0;
    in_elem_size = sizeof(int32_t);

    in_args.numInSamples = -1;

    in_buf.numBufs = 1;
    in_buf.bufs = (void **)&dummy_buf;
    in_buf.bufferIdentifiers = &in_identifier;
    in_buf.bufSizes = &in_size;
    in_buf.bufElSizes = &in_elem_size;

    out_ptr = enc_buf;
    out_size = sizeof(enc_buf);
    out_elem_size = 1;

    out_buf.numBufs = 1;
    out_buf.bufs = &out_ptr;
    out_buf.bufferIdentifiers = &out_identifier;
    out_buf.bufSizes = &out_size;
    out_buf.bufElSizes = &out_elem_size;

    aac->state = AAC_BUSY;

    for (;;) {
        if ((ret = aacEncEncode_butt(aac->handle, &in_buf, &out_buf, &in_args, &out_args)) != AACENC_OK) {
            if (ret == AACENC_ENCODE_EOF) {
                break;
            }
            else {
                // NOTE: When using the asan profile on macOS the flushing fails
                printf("AAC flushing error: 0x%04X\n", ret);
                aac->state = AAC_READY;
                return 1;
            }
        }

        if (out_args.numOutBytes > 0) {
            uint32_t dur = aac->info.frameLength > 0 ? (uint32_t)aac->info.frameLength : 1024u;
            if (aac->raw_au_mode) {
                aac_raw_queue_push(aac, (unsigned char *)enc_buf, out_args.numOutBytes, dur, 1);
            }
            else if (mux) {
                if (fmp4_add_au(aac, (unsigned char *)enc_buf, out_args.numOutBytes, dur, 1) != 0) {
                    aac->state = AAC_READY;
                    return 1;
                }
            }
            else {
                aac_write_raw(file, (unsigned char *)enc_buf, out_args.numOutBytes, "AAC");
            }
        }
    }

    aac->state = AAC_READY;

    if (mux) {
        if (fmp4_write_out(aac, file, 1) != 0) {
            print_info("AAC: unable to write MP4 trailer", 1);
            return 1;
        }
    }
    else if (!aac->raw_au_mode) {
        fflush(file);
    }

    return 0;
}
int aac_enc_get_samplerate(aac_enc *aac)
{
    if (aac->xhe_handle != NULL) {
        return aac->samplerate;
    }
    //    return aacEncoder_GetParam_butt(aac->handle, AACENC_SAMPLERATE);
    return aacEncoder_GetParam_butt(aac->handle, AACENC_SAMPLERATE);
}
#endif
