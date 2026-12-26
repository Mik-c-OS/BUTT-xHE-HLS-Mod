// Generic fragmented MP4 (CMAF) live muxer for Opus and FLAC
//
// This program is free software; you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation; either version 2, or (at your option)
// any later version.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "fmp4_mux.h"

typedef struct {
    unsigned char *data;
    size_t len;
    size_t cap;
    int err;
} m_buf;

typedef struct {
    uint32_t dur;
    uint32_t size;
    uint32_t flags;
} m_sample;

struct fmp4_mux {
    int codec;
    uint32_t timescale;
    uint32_t frame_len;
    int channels;
    m_buf out;
    size_t out_pos;
    unsigned char *frag;
    size_t frag_len;
    size_t frag_cap;
    m_sample *samples;
    int nsamples;
    int cap_samples;
    uint32_t frag_dur;
    uint64_t next_bt;
    uint32_t seq;
};

static int mb_reserve(m_buf *b, size_t extra)
{
    if (b->err) {
        return 1;
    }
    if (b->len + extra <= b->cap) {
        return 0;
    }
    size_t ncap = b->cap > 0 ? b->cap : 2048;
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

static void mb_put(m_buf *b, const void *src, size_t n)
{
    if (n == 0 || b->err) {
        return;
    }
    if (mb_reserve(b, n) != 0) {
        return;
    }
    memcpy(b->data + b->len, src, n);
    b->len += n;
}

static void mb_u8(m_buf *b, unsigned v)
{
    unsigned char c = (unsigned char)v;
    mb_put(b, &c, 1);
}

static void mb_u16(m_buf *b, uint16_t v)
{
    unsigned char c[2];
    c[0] = (unsigned char)(v >> 8);
    c[1] = (unsigned char)v;
    mb_put(b, c, 2);
}

static void mb_u24(m_buf *b, uint32_t v)
{
    mb_u8(b, (v >> 16) & 0xff);
    mb_u8(b, (v >> 8) & 0xff);
    mb_u8(b, v & 0xff);
}

static void mb_u32(m_buf *b, uint32_t v)
{
    unsigned char c[4];
    c[0] = (unsigned char)(v >> 24);
    c[1] = (unsigned char)(v >> 16);
    c[2] = (unsigned char)(v >> 8);
    c[3] = (unsigned char)v;
    mb_put(b, c, 4);
}

static void mb_u64(m_buf *b, uint64_t v)
{
    mb_u32(b, (uint32_t)(v >> 32));
    mb_u32(b, (uint32_t)v);
}

static void mb_zeros(m_buf *b, int n)
{
    static const unsigned char z[32] = {0};
    while (n > 0) {
        int c = n > 32 ? 32 : n;
        mb_put(b, z, (size_t)c);
        n -= c;
    }
}

static void mb_extlen(m_buf *b, uint32_t len)
{
    mb_u8(b, 0x80 | ((len >> 21) & 0x7f));
    mb_u8(b, 0x80 | ((len >> 14) & 0x7f));
    mb_u8(b, 0x80 | ((len >> 7) & 0x7f));
    mb_u8(b, len & 0x7f);
}

static size_t mb_box_begin(m_buf *b, const char *type)
{
    size_t off = b->len;
    mb_u32(b, 0);
    mb_put(b, type, 4);
    return off;
}

static void mb_box_end(m_buf *b, size_t off)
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

static void mb_matrix(m_buf *b)
{
    mb_u32(b, 0x00010000); mb_u32(b, 0); mb_u32(b, 0);
    mb_u32(b, 0); mb_u32(b, 0x00010000); mb_u32(b, 0);
    mb_u32(b, 0); mb_u32(b, 0); mb_u32(b, 0x40000000);
}

static int build_init_opus(struct fmp4_mux *m, const unsigned char *head, int head_len)
{
    m_buf *b = &m->out;
    size_t b_ftyp, b_moov, b_mvhd, b_trak, b_tkhd, b_mdia, b_mdhd, b_hdlr;
    size_t b_minf, b_smhd, b_dinf, b_dref, b_url, b_stbl, b_stsd;
    size_t b_entry, b_dops, b_stts, b_stsc, b_stsz, b_stco, b_mvex, b_trex;
    uint32_t sr = m->timescale;
    int channels, mapping, i;

    if (head == NULL || head_len < 19 || memcmp(head, "OpusHead", 8) != 0) {
        return 1;
    }
    channels = head[9];
    mapping = head[18];
    if (channels < 1) {
        return 1;
    }

    b_ftyp = mb_box_begin(b, "ftyp");
    mb_put(b, "iso6", 4);
    mb_u32(b, 0);
    mb_put(b, "iso6", 4);
    mb_put(b, "isom", 4);
    mb_put(b, "cmfc", 4);
    mb_put(b, "mp41", 4);
    mb_put(b, "mp42", 4);
    mb_put(b, "dash", 4);
    mb_box_end(b, b_ftyp);

    b_moov = mb_box_begin(b, "moov");

    b_mvhd = mb_box_begin(b, "mvhd");
    mb_u32(b, 0);                    /* version 0, flags 0 */
    mb_u32(b, 0); mb_u32(b, 0);      /* creation, modification */
    mb_u32(b, sr);                   /* timescale */
    mb_u32(b, 0);                    /* duration: live/fragmented */
    mb_u32(b, 0x00010000);           /* rate */
    mb_u16(b, 0x0100);               /* volume */
    mb_zeros(b, 10);
    mb_matrix(b);
    mb_zeros(b, 24);
    mb_u32(b, 2);                    /* next_track_ID */
    mb_box_end(b, b_mvhd);

    b_trak = mb_box_begin(b, "trak");

    b_tkhd = mb_box_begin(b, "tkhd");
    mb_u32(b, 0x00000007);
    mb_u32(b, 0); mb_u32(b, 0);
    mb_u32(b, 1);                    /* track_ID */
    mb_u32(b, 0);
    mb_u32(b, 0);                    /* duration */
    mb_zeros(b, 8);
    mb_u16(b, 0); mb_u16(b, 0);
    mb_u16(b, 0x0100); mb_u16(b, 0);
    mb_matrix(b);
    mb_u32(b, 0); mb_u32(b, 0);
    mb_box_end(b, b_tkhd);

    b_mdia = mb_box_begin(b, "mdia");

    b_mdhd = mb_box_begin(b, "mdhd");
    mb_u32(b, 0);
    mb_u32(b, 0); mb_u32(b, 0);
    mb_u32(b, sr);
    mb_u32(b, 0);
    mb_u16(b, 0x55c4); mb_u16(b, 0); /* language "und" */
    mb_box_end(b, b_mdhd);

    b_hdlr = mb_box_begin(b, "hdlr");
    mb_u32(b, 0);
    mb_u32(b, 0);
    mb_put(b, "soun", 4);
    mb_zeros(b, 12);
    mb_u8(b, 0);
    mb_box_end(b, b_hdlr);

    b_minf = mb_box_begin(b, "minf");

    b_smhd = mb_box_begin(b, "smhd");
    mb_u32(b, 0);
    mb_u16(b, 0);
    mb_u16(b, 0);
    mb_box_end(b, b_smhd);

    b_dinf = mb_box_begin(b, "dinf");
    b_dref = mb_box_begin(b, "dref");
    mb_u32(b, 0);
    mb_u32(b, 1);
    b_url = mb_box_begin(b, "url ");
    mb_u32(b, 1);
    mb_box_end(b, b_url);
    mb_box_end(b, b_dref);
    mb_box_end(b, b_dinf);

    b_stbl = mb_box_begin(b, "stbl");

    b_stsd = mb_box_begin(b, "stsd");
    mb_u32(b, 0);
    mb_u32(b, 1);
    b_entry = mb_box_begin(b, "Opus");
    mb_zeros(b, 6);
    mb_u16(b, 1);                    /* data_reference_index */
    mb_zeros(b, 8);
    mb_u16(b, (uint16_t)channels);
    mb_u16(b, 16);                   /* samplesize */
    mb_u16(b, 0);                    /* pre_defined */
    mb_u16(b, 0);                    /* reserved */
    mb_u32(b, 48000u << 16);         /* Opus always decodes at 48 kHz */
    b_dops = mb_box_begin(b, "dOps");
    mb_u8(b, 0);                     /* Version */
    mb_u8(b, (unsigned)channels);    /* OutputChannelCount */
    mb_u16(b, (uint16_t)(head[10] | (head[11] << 8))); /* PreSkip */
    mb_u32(b, (uint32_t)head[12] | ((uint32_t)head[13] << 8) |
              ((uint32_t)head[14] << 16) | ((uint32_t)head[15] << 24)); /* InputSampleRate */
    mb_u16(b, (uint16_t)(head[16] | (head[17] << 8))); /* OutputGain */
    mb_u8(b, (unsigned)mapping);     /* ChannelMappingFamily */
    if (mapping != 0) {
        if (head_len < 21 + channels) {
            return 1;
        }
        mb_u8(b, head[19]);          /* StreamCount */
        mb_u8(b, head[20]);          /* CoupledCount */
        for (i = 0; i < channels; i++) {
            mb_u8(b, head[21 + i]);
        }
    }
    mb_box_end(b, b_dops);
    mb_box_end(b, b_entry);
    mb_box_end(b, b_stsd);

    b_stts = mb_box_begin(b, "stts");
    mb_u32(b, 0); mb_u32(b, 0);
    mb_box_end(b, b_stts);
    b_stsc = mb_box_begin(b, "stsc");
    mb_u32(b, 0); mb_u32(b, 0);
    mb_box_end(b, b_stsc);
    b_stsz = mb_box_begin(b, "stsz");
    mb_u32(b, 0); mb_u32(b, 0); mb_u32(b, 0);
    mb_box_end(b, b_stsz);
    b_stco = mb_box_begin(b, "stco");
    mb_u32(b, 0); mb_u32(b, 0);
    mb_box_end(b, b_stco);

    mb_box_end(b, b_stbl);
    mb_box_end(b, b_minf);
    mb_box_end(b, b_mdia);
    mb_box_end(b, b_trak);

    b_mvex = mb_box_begin(b, "mvex");
    b_trex = mb_box_begin(b, "trex");
    mb_u32(b, 0);
    mb_u32(b, 1);                    /* track_ID */
    mb_u32(b, 1);                    /* default_sample_description_index */
    mb_u32(b, m->frame_len);         /* default_sample_duration */
    mb_u32(b, 0);
    mb_u32(b, 0);
    mb_box_end(b, b_trex);
    mb_box_end(b, b_mvex);

    mb_box_end(b, b_moov);
    return b->err ? 1 : 0;
}

static int build_init_flac(struct fmp4_mux *m, const unsigned char *si, int si_len)
{
    m_buf *b = &m->out;
    size_t b_ftyp, b_moov, b_mvhd, b_trak, b_tkhd, b_mdia, b_mdhd, b_hdlr;
    size_t b_minf, b_smhd, b_dinf, b_dref, b_url, b_stbl, b_stsd;
    size_t b_entry, b_dfla, b_stts, b_stsc, b_stsz, b_stco, b_mvex, b_trex;
    uint32_t sr = m->timescale;
    unsigned int channels = (unsigned int)m->channels;
    unsigned int bps = 16;

    if (si == NULL || si_len != 34) {
        return 1;
    }
    /* STREAMINFO: sample rate 20 bit, channels 3 bit, bits per sample 5 bit. */
    sr = ((uint32_t)si[10] << 12) | ((uint32_t)si[11] << 4) | ((uint32_t)si[12] >> 4);
    channels = (unsigned int)(((si[12] >> 1) & 0x07) + 1);
    bps = (unsigned int)((((si[12] & 0x01) << 4) | ((si[13] >> 4) & 0x0f)) + 1);
    if (sr == 0) {
        return 1;
    }
    m->timescale = sr;
    m->channels = (int)channels;

    b_ftyp = mb_box_begin(b, "ftyp");
    mb_put(b, "iso6", 4);
    mb_u32(b, 0);
    mb_put(b, "iso6", 4);
    mb_put(b, "isom", 4);
    mb_put(b, "cmfc", 4);
    mb_put(b, "mp41", 4);
    mb_put(b, "mp42", 4);
    mb_put(b, "dash", 4);
    mb_box_end(b, b_ftyp);

    b_moov = mb_box_begin(b, "moov");

    b_mvhd = mb_box_begin(b, "mvhd");
    mb_u32(b, 0);
    mb_u32(b, 0); mb_u32(b, 0);
    mb_u32(b, sr);
    mb_u32(b, 0);
    mb_u32(b, 0x00010000);
    mb_u16(b, 0x0100);
    mb_zeros(b, 10);
    mb_matrix(b);
    mb_zeros(b, 24);
    mb_u32(b, 2);
    mb_box_end(b, b_mvhd);

    b_trak = mb_box_begin(b, "trak");

    b_tkhd = mb_box_begin(b, "tkhd");
    mb_u32(b, 0x00000007);
    mb_u32(b, 0); mb_u32(b, 0);
    mb_u32(b, 1);
    mb_u32(b, 0);
    mb_u32(b, 0);
    mb_zeros(b, 8);
    mb_u16(b, 0); mb_u16(b, 0);
    mb_u16(b, 0x0100); mb_u16(b, 0);
    mb_matrix(b);
    mb_u32(b, 0); mb_u32(b, 0);
    mb_box_end(b, b_tkhd);

    b_mdia = mb_box_begin(b, "mdia");

    b_mdhd = mb_box_begin(b, "mdhd");
    mb_u32(b, 0);
    mb_u32(b, 0); mb_u32(b, 0);
    mb_u32(b, sr);
    mb_u32(b, 0);
    mb_u16(b, 0x55c4); mb_u16(b, 0);
    mb_box_end(b, b_mdhd);

    b_hdlr = mb_box_begin(b, "hdlr");
    mb_u32(b, 0);
    mb_u32(b, 0);
    mb_put(b, "soun", 4);
    mb_zeros(b, 12);
    mb_u8(b, 0);
    mb_box_end(b, b_hdlr);

    b_minf = mb_box_begin(b, "minf");

    b_smhd = mb_box_begin(b, "smhd");
    mb_u32(b, 0);
    mb_u16(b, 0);
    mb_u16(b, 0);
    mb_box_end(b, b_smhd);

    b_dinf = mb_box_begin(b, "dinf");
    b_dref = mb_box_begin(b, "dref");
    mb_u32(b, 0);
    mb_u32(b, 1);
    b_url = mb_box_begin(b, "url ");
    mb_u32(b, 1);
    mb_box_end(b, b_url);
    mb_box_end(b, b_dref);
    mb_box_end(b, b_dinf);

    b_stbl = mb_box_begin(b, "stbl");

    b_stsd = mb_box_begin(b, "stsd");
    mb_u32(b, 0);
    mb_u32(b, 1);
    b_entry = mb_box_begin(b, "fLaC");
    mb_zeros(b, 6);
    mb_u16(b, 1);
    mb_zeros(b, 8);
    mb_u16(b, (uint16_t)channels);
    mb_u16(b, (uint16_t)bps);
    mb_u16(b, 0);
    mb_u16(b, 0);
    mb_u32(b, sr << 16);
    b_dfla = mb_box_begin(b, "dfLa");
    mb_u32(b, 0);                    /* version 0, flags 0 */
    mb_u8(b, 0x80 | 0);              /* last metadata block, STREAMINFO */
    mb_u24(b, 34);
    mb_put(b, si, 34);
    mb_box_end(b, b_dfla);
    mb_box_end(b, b_entry);
    mb_box_end(b, b_stsd);

    b_stts = mb_box_begin(b, "stts");
    mb_u32(b, 0); mb_u32(b, 0);
    mb_box_end(b, b_stts);
    b_stsc = mb_box_begin(b, "stsc");
    mb_u32(b, 0); mb_u32(b, 0);
    mb_box_end(b, b_stsc);
    b_stsz = mb_box_begin(b, "stsz");
    mb_u32(b, 0); mb_u32(b, 0); mb_u32(b, 0);
    mb_box_end(b, b_stsz);
    b_stco = mb_box_begin(b, "stco");
    mb_u32(b, 0); mb_u32(b, 0);
    mb_box_end(b, b_stco);

    mb_box_end(b, b_stbl);
    mb_box_end(b, b_minf);
    mb_box_end(b, b_mdia);
    mb_box_end(b, b_trak);

    b_mvex = mb_box_begin(b, "mvex");
    b_trex = mb_box_begin(b, "trex");
    mb_u32(b, 0);
    mb_u32(b, 1);
    mb_u32(b, 1);
    mb_u32(b, m->frame_len);
    mb_u32(b, 0);
    mb_u32(b, 0);
    mb_box_end(b, b_trex);
    mb_box_end(b, b_mvex);

    mb_box_end(b, b_moov);
    return b->err ? 1 : 0;
}

static int build_init_mp3_pcm(struct fmp4_mux *m, int is_pcm, int bit_depth, int float32)
{
    m_buf *b = &m->out;
    size_t b_ftyp, b_moov, b_mvhd, b_trak, b_tkhd, b_mdia, b_mdhd, b_hdlr;
    size_t b_minf, b_smhd, b_dinf, b_dref, b_url, b_stbl, b_stsd;
    size_t b_entry, b_stts, b_stsc, b_stsz, b_stco, b_mvex, b_trex;
    uint32_t sr = m->timescale;
    unsigned int channels = (unsigned int)m->channels;
    const char *entry_type;

    if (sr == 0 || channels < 1) return 1;
    entry_type = is_pcm ? (float32 ? "fpcm" : "ipcm") : "mp4a";

    b_ftyp = mb_box_begin(b, "ftyp");
    mb_put(b, "iso6", 4); mb_u32(b, 0);
    mb_put(b, "iso6", 4); mb_put(b, "isom", 4); mb_put(b, "cmfc", 4);
    mb_put(b, "mp41", 4); mb_put(b, "mp42", 4); mb_put(b, "dash", 4);
    mb_box_end(b, b_ftyp);

    b_moov = mb_box_begin(b, "moov");
    b_mvhd = mb_box_begin(b, "mvhd");
    mb_u32(b, 0); mb_u32(b, 0); mb_u32(b, 0);
    mb_u32(b, sr); mb_u32(b, 0);
    mb_u32(b, 0x00010000); mb_u16(b, 0x0100); mb_zeros(b, 10);
    mb_matrix(b); mb_zeros(b, 24); mb_u32(b, 2);
    mb_box_end(b, b_mvhd);

    b_trak = mb_box_begin(b, "trak");
    b_tkhd = mb_box_begin(b, "tkhd");
    mb_u32(b, 0x00000007); mb_u32(b, 0); mb_u32(b, 0);
    mb_u32(b, 1); mb_u32(b, 0); mb_u32(b, 0); mb_zeros(b, 8);
    mb_u16(b, 0); mb_u16(b, 0); mb_u16(b, 0x0100); mb_u16(b, 0);
    mb_matrix(b); mb_u32(b, 0); mb_u32(b, 0);
    mb_box_end(b, b_tkhd);

    b_mdia = mb_box_begin(b, "mdia");
    b_mdhd = mb_box_begin(b, "mdhd");
    mb_u32(b, 0); mb_u32(b, 0); mb_u32(b, 0);
    mb_u32(b, sr); mb_u32(b, 0);
    mb_u16(b, 0x55c4); mb_u16(b, 0);
    mb_box_end(b, b_mdhd);
    b_hdlr = mb_box_begin(b, "hdlr");
    mb_u32(b, 0); mb_u32(b, 0); mb_put(b, "soun", 4);
    mb_zeros(b, 12); mb_u8(b, 0);
    mb_box_end(b, b_hdlr);

    b_minf = mb_box_begin(b, "minf");
    b_smhd = mb_box_begin(b, "smhd");
    mb_u32(b, 0); mb_u16(b, 0); mb_u16(b, 0);
    mb_box_end(b, b_smhd);
    b_dinf = mb_box_begin(b, "dinf");
    b_dref = mb_box_begin(b, "dref");
    mb_u32(b, 0); mb_u32(b, 1);
    b_url = mb_box_begin(b, "url ");
    mb_u32(b, 1);
    mb_box_end(b, b_url); mb_box_end(b, b_dref); mb_box_end(b, b_dinf);

    b_stbl = mb_box_begin(b, "stbl");
    b_stsd = mb_box_begin(b, "stsd");
    mb_u32(b, 0); mb_u32(b, 1);
    b_entry = mb_box_begin(b, entry_type);
    mb_zeros(b, 6); mb_u16(b, 1); mb_zeros(b, 8);
    mb_u16(b, (uint16_t)channels);
    mb_u16(b, 16);                 /* base samplesize (pcmC carries real size) */
    mb_u16(b, 0); mb_u16(b, 0);
    mb_u32(b, sr << 16);
    if (!is_pcm) {
        size_t b_esds, b_dcd, b_sl;
        unsigned char oti = (sr <= 24000u) ? 0x69 : 0x6B;
        b_esds = mb_box_begin(b, "esds");
        mb_u32(b, 0);
        mb_u8(b, 0x03); mb_extlen(b, 27);
        mb_u16(b, 1); mb_u8(b, 0);
        b_dcd = mb_box_begin(b, "x"); /* placeholder not used: write manually */
        (void)b_dcd;
        /* Rewind the 8-byte placeholder created by mb_box_begin. */
        b->len -= 8;
        mb_u8(b, 0x04); mb_extlen(b, 13);
        mb_u8(b, oti); mb_u8(b, 0x15);
        mb_u8(b, 0); mb_u16(b, 0);
        mb_u32(b, 0); mb_u32(b, 0);
        b_sl = b->len;
        (void)b_sl;
        mb_u8(b, 0x06); mb_extlen(b, 1); mb_u8(b, 0x02);
        mb_box_end(b, b_esds);
    }
    else {
        if (channels > 1) {
            size_t b_chnl = mb_box_begin(b, "chnl");
            mb_u32(b, 0);
            mb_u8(b, 1);           /* stream_structure */
            mb_u8(b, (unsigned)channels == 2 ? 2 : 0);
            if (channels == 2) {
                mb_zeros(b, 8);
            }
            mb_box_end(b, b_chnl);
        }
        {
            size_t b_pcmc = mb_box_begin(b, "pcmC");
            mb_u32(b, 0);
            mb_u8(b, 1);           /* little-endian */
            mb_u8(b, (unsigned char)bit_depth);
            mb_box_end(b, b_pcmc);
        }
    }
    mb_box_end(b, b_entry);
    mb_box_end(b, b_stsd);

    b_stts = mb_box_begin(b, "stts"); mb_u32(b, 0); mb_u32(b, 0); mb_box_end(b, b_stts);
    b_stsc = mb_box_begin(b, "stsc"); mb_u32(b, 0); mb_u32(b, 0); mb_box_end(b, b_stsc);
    b_stsz = mb_box_begin(b, "stsz"); mb_u32(b, 0); mb_u32(b, 0); mb_u32(b, 0); mb_box_end(b, b_stsz);
    b_stco = mb_box_begin(b, "stco"); mb_u32(b, 0); mb_u32(b, 0); mb_box_end(b, b_stco);
    mb_box_end(b, b_stbl); mb_box_end(b, b_minf); mb_box_end(b, b_mdia); mb_box_end(b, b_trak);

    b_mvex = mb_box_begin(b, "mvex");
    b_trex = mb_box_begin(b, "trex");
    mb_u32(b, 0); mb_u32(b, 1); mb_u32(b, 1);
    mb_u32(b, m->frame_len); mb_u32(b, 0); mb_u32(b, 0);
    mb_box_end(b, b_trex); mb_box_end(b, b_mvex);
    mb_box_end(b, b_moov);
    return b->err ? 1 : 0;
}

struct fmp4_mux *fmp4_mux_create_mp3(uint32_t samplerate, int channels, uint32_t frame_len)
{
    struct fmp4_mux *m;
    if (samplerate == 0 || channels < 1) return NULL;
    m = (struct fmp4_mux *)calloc(1, sizeof(*m));
    if (m == NULL) return NULL;
    m->codec = FMP4_CODEC_MP3;
    m->timescale = samplerate;
    m->frame_len = frame_len;
    m->channels = channels;
    m->seq = 1;
    if (build_init_mp3_pcm(m, 0, 0, 0) != 0) {
        fmp4_mux_free(m);
        return NULL;
    }
    return m;
}

struct fmp4_mux *fmp4_mux_create_pcm(uint32_t samplerate, int channels, uint32_t frame_len,
                                     int bit_depth, int float32)
{
    struct fmp4_mux *m;
    if (samplerate == 0 || channels < 1) return NULL;
    if (float32) bit_depth = 32;
    if (bit_depth != 16 && bit_depth != 24 && bit_depth != 32) return NULL;
    m = (struct fmp4_mux *)calloc(1, sizeof(*m));
    if (m == NULL) return NULL;
    m->codec = FMP4_CODEC_PCM;
    m->timescale = samplerate;
    m->frame_len = frame_len;
    m->channels = channels;
    m->seq = 1;
    if (build_init_mp3_pcm(m, 1, bit_depth, float32) != 0) {
        fmp4_mux_free(m);
        return NULL;
    }
    return m;
}

struct fmp4_mux *fmp4_mux_create(int codec, uint32_t samplerate, int channels,
                                 uint32_t frame_len, const unsigned char *config,
                                 int config_len)
{
    struct fmp4_mux *m;
    int ret;

    if (samplerate == 0 || channels < 1 || config == NULL || config_len <= 0) {
        return NULL;
    }
    m = (struct fmp4_mux *)calloc(1, sizeof(*m));
    if (m == NULL) {
        return NULL;
    }
    m->codec = codec;
    m->timescale = samplerate;
    m->frame_len = frame_len;
    m->channels = channels;
    m->seq = 1;
    m->next_bt = 0;

    if (codec == FMP4_CODEC_OPUS) {
        ret = build_init_opus(m, config, config_len);
    }
    else if (codec == FMP4_CODEC_FLAC) {
        ret = build_init_flac(m, config, config_len);
    }
    else {
        ret = 1;
    }
    if (ret != 0) {
        fmp4_mux_free(m);
        return NULL;
    }
    return m;
}

void fmp4_mux_free(struct fmp4_mux *m)
{
    if (m == NULL) {
        return;
    }
    free(m->out.data);
    free(m->frag);
    free(m->samples);
    free(m);
}

static int flush_fragment(struct fmp4_mux *m)
{
    m_buf moof = {0};
    size_t box, mfhd, traf, tfhd, tfdt, trun, data_off_pos;
    uint32_t data_offset;
    int i;

    if (m->nsamples <= 0) {
        return 0;
    }

    box = mb_box_begin(&moof, "moof");

    mfhd = mb_box_begin(&moof, "mfhd");
    mb_u32(&moof, 0);
    mb_u32(&moof, m->seq++);
    mb_box_end(&moof, mfhd);

    traf = mb_box_begin(&moof, "traf");

    tfhd = mb_box_begin(&moof, "tfhd");
    mb_u32(&moof, 0x00020000);       /* default-base-is-moof */
    mb_u32(&moof, 1);
    mb_box_end(&moof, tfhd);

    tfdt = mb_box_begin(&moof, "tfdt");
    mb_u32(&moof, 0x01000000);       /* version 1 */
    mb_u64(&moof, m->next_bt);
    mb_box_end(&moof, tfdt);

    trun = mb_box_begin(&moof, "trun");
    mb_u32(&moof, 0x00000701);       /* data-offset, duration, size, flags */
    mb_u32(&moof, (uint32_t)m->nsamples);
    data_off_pos = moof.len;
    mb_u32(&moof, 0);
    for (i = 0; i < m->nsamples; i++) {
        mb_u32(&moof, m->samples[i].dur);
        mb_u32(&moof, m->samples[i].size);
        mb_u32(&moof, m->samples[i].flags);
    }
    mb_box_end(&moof, trun);

    mb_box_end(&moof, traf);
    mb_box_end(&moof, box);

    if (moof.err || moof.data == NULL) {
        free(moof.data);
        return 1;
    }
    data_offset = (uint32_t)moof.len + 8;
    moof.data[data_off_pos + 0] = (unsigned char)(data_offset >> 24);
    moof.data[data_off_pos + 1] = (unsigned char)(data_offset >> 16);
    moof.data[data_off_pos + 2] = (unsigned char)(data_offset >> 8);
    moof.data[data_off_pos + 3] = (unsigned char)data_offset;

    mb_put(&m->out, moof.data, moof.len);
    free(moof.data);
    mb_u32(&m->out, (uint32_t)(8 + m->frag_len));
    mb_put(&m->out, "mdat", 4);
    mb_put(&m->out, m->frag, m->frag_len);

    m->next_bt += m->frag_dur;
    m->frag_len = 0;
    m->nsamples = 0;
    m->frag_dur = 0;
    return m->out.err ? 1 : 0;
}

int fmp4_mux_add_frame(struct fmp4_mux *m, const unsigned char *data, int len,
                       uint32_t dur, int sync)
{
    if (m == NULL || data == NULL || len <= 0) {
        return 0;
    }
    if (dur == 0) {
        dur = m->frame_len != 0 ? m->frame_len : m->timescale / 25;
    }

    /* Cut a fragment after about one second: live HLS/DASH segments should
       stay short and every audio frame is an independent access point. */
    if (m->nsamples > 0 && m->frag_dur + dur > m->timescale) {
        if (flush_fragment(m) != 0) {
            return 1;
        }
    }

    if (m->nsamples >= m->cap_samples) {
        int ncap = m->cap_samples > 0 ? m->cap_samples * 2 : 64;
        m_sample *ns = (m_sample *)realloc(m->samples, (size_t)ncap * sizeof(m_sample));
        if (ns == NULL) {
            return 1;
        }
        m->samples = ns;
        m->cap_samples = ncap;
    }
    if (m->frag_len + (size_t)len > m->frag_cap) {
        size_t ncap = m->frag_cap > 0 ? m->frag_cap : 8192;
        while (ncap < m->frag_len + (size_t)len) {
            ncap *= 2;
        }
        unsigned char *nf = (unsigned char *)realloc(m->frag, ncap);
        if (nf == NULL) {
            return 1;
        }
        m->frag = nf;
        m->frag_cap = ncap;
    }
    memcpy(m->frag + m->frag_len, data, (size_t)len);
    m->frag_len += (size_t)len;

    m->samples[m->nsamples].dur = dur;
    m->samples[m->nsamples].size = (uint32_t)len;
    m->samples[m->nsamples].flags = sync ? 0x02000000u : 0x01010000u;
    m->nsamples++;
    m->frag_dur += dur;
    return 0;
}

int fmp4_mux_flush(struct fmp4_mux *m)
{
    if (m == NULL) {
        return 0;
    }
    return flush_fragment(m);
}

int fmp4_mux_drain(struct fmp4_mux *m, char *out, int max_len)
{
    size_t avail, n;

    if (m == NULL || out == NULL || max_len <= 0) {
        return 0;
    }
    avail = m->out.len - m->out_pos;
    if (avail == 0) {
        return 0;
    }
    n = avail < (size_t)max_len ? avail : (size_t)max_len;
    memcpy(out, m->out.data + m->out_pos, n);
    m->out_pos += n;
    if (m->out_pos >= m->out.len) {
        m->out.len = 0;
        m->out_pos = 0;
    }
    return (int)n;
}
