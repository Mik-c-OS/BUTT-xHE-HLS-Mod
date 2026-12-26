// Minimal live WebM (Matroska/EBML) muxer for Vorbis
//
// This program is free software; you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation; either version 2, or (at your option)
// any later version.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "webm_mux.h"

#define WEBM_CLUSTER_MS 2000

typedef struct {
    unsigned char *data;
    size_t len;
    size_t cap;
    int err;
} w_buf;

struct webm_mux {
    int samplerate;
    int channels;
    int is_webm;
    int64_t last_tc;
    int64_t cluster_start_ms;
    int cluster_open;
    size_t duration_offset;
    w_buf out;
    size_t out_pos;
};

static int wb_reserve(w_buf *b, size_t extra)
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

static void wb_put(w_buf *b, const void *src, size_t n)
{
    if (n == 0 || b->err) {
        return;
    }
    if (wb_reserve(b, n) != 0) {
        return;
    }
    memcpy(b->data + b->len, src, n);
    b->len += n;
}

static void wb_u8(w_buf *b, unsigned v)
{
    unsigned char c = (unsigned char)v;
    wb_put(b, &c, 1);
}

static void wb_be(w_buf *b, uint64_t v, int n)
{
    int i;
    for (i = n - 1; i >= 0; i--) {
        wb_u8(b, (unsigned)((v >> (i * 8)) & 0xff));
    }
}

static void wb_id(w_buf *b, uint32_t id, int n)
{
    wb_be(b, id, n);
}

/* EBML variable length size (definite). */
static void wb_size(w_buf *b, uint64_t v)
{
    int n = 1;
    while (n < 8 && v >= (((uint64_t)1 << (7 * n)) - 1)) {
        n++;
    }
    uint64_t marker = (uint64_t)1 << (7 * n);
    wb_be(b, marker | v, n);
}

static int wb_size_len(uint64_t v)
{
    int n = 1;
    while (n < 8 && v >= (((uint64_t)1 << (7 * n)) - 1)) {
        n++;
    }
    return n;
}

/* Unknown size: 8-byte vint with all value bits set. */
static void wb_unknown_size(w_buf *b)
{
    int i;
    wb_u8(b, 0x01);
    for (i = 0; i < 7; i++) {
        wb_u8(b, 0xff);
    }
}

/* EBML element IDs carry their own length marker in the first byte. */
static int wb_id_len(uint32_t id)
{
    if (id >= 0x01000000u) {
        return 4;
    }
    if (id >= 0x00010000u) {
        return 3;
    }
    if (id >= 0x00000100u) {
        return 2;
    }
    return 1;
}

static void wb_elem(w_buf *b, uint32_t id, int id_len, const void *data, size_t len)
{
    (void)id_len;
    wb_id(b, id, wb_id_len(id));
    wb_size(b, (uint64_t)len);
    wb_put(b, data, len);
}

static void wb_elem_buf(w_buf *b, uint32_t id, int id_len, const w_buf *child)
{
    if (child->err) {
        b->err = 1;
        return;
    }
    wb_elem(b, id, id_len, child->data, child->len);
}

static void wb_uint_elem(w_buf *b, uint32_t id, uint64_t v)
{
    unsigned char c[8];
    int n = 1;
    int i;
    while (n < 8 && v >= ((uint64_t)1 << (8 * n))) {
        n++;
    }
    for (i = 0; i < n; i++) {
        c[i] = (unsigned char)((v >> ((n - 1 - i) * 8)) & 0xff);
    }
    wb_elem(b, id, 1, c, (size_t)n);
}

static void wb_str_elem(w_buf *b, uint32_t id, const char *s)
{
    wb_elem(b, id, 1, s, strlen(s));
}

static void wb_float_elem(w_buf *b, uint32_t id, double v)
{
    uint64_t bits;
    unsigned char c[8];
    int i;
    memcpy(&bits, &v, sizeof(bits));
    for (i = 0; i < 8; i++) {
        c[i] = (unsigned char)((bits >> ((7 - i) * 8)) & 0xff);
    }
    wb_elem(b, id, 1, c, 8);
}

static void xiph_lace_size(w_buf *b, size_t size)
{
    while (size >= 255) {
        wb_u8(b, 255);
        size -= 255;
    }
    wb_u8(b, (unsigned)size);
}

struct webm_mux *webm_mux_create_generic_ex(int samplerate, int channels,
                                            const char *codec_id,
                                            const unsigned char *priv_data, int priv_len,
                                            int is_webm,
                                            uint64_t codec_delay_ns,
                                            uint64_t seek_preroll_ns,
                                            uint32_t default_duration_ns,
                                            int bit_depth)
{
    struct webm_mux *m;
    w_buf ebml = {0}, info = {0}, tracks = {0}, entry = {0}, audio = {0};
    size_t duration_in_info;
    size_t out_before_info;
    size_t info_elem_size_len;

    if (samplerate <= 0 || channels < 1 || codec_id == NULL ||
        (priv_len > 0 && priv_data == NULL) || priv_len < 0) {
        return NULL;
    }
    m = (struct webm_mux *)calloc(1, sizeof(*m));
    if (m == NULL) {
        return NULL;
    }
    m->samplerate = samplerate;
    m->channels = channels;
    m->is_webm = is_webm ? 1 : 0;
    m->last_tc = -1;
    m->cluster_start_ms = 0;
    m->cluster_open = 0;

    /* EBML header */
    wb_uint_elem(&ebml, 0x4286, 1);
    wb_uint_elem(&ebml, 0x42F7, 1);
    wb_uint_elem(&ebml, 0x42F2, 4);
    wb_uint_elem(&ebml, 0x42F3, 8);
    wb_str_elem(&ebml, 0x4282, m->is_webm ? "webm" : "matroska");
    wb_uint_elem(&ebml, 0x4287, 4);
    wb_uint_elem(&ebml, 0x4285, 2);
    wb_elem_buf(&m->out, 0x1A45DFA3, 4, &ebml);

    /* Segment with unknown size (live/streaming layout). */
    wb_id(&m->out, 0x18538067, 4);
    wb_unknown_size(&m->out);

    /* Info with a Duration placeholder (patched on recording stop). */
    wb_uint_elem(&info, 0x2AD7B1, 1000000);
    duration_in_info = info.len;
    wb_float_elem(&info, 0x4489, 0.0);
    wb_str_elem(&info, 0x4D80, "BUTT");
    wb_str_elem(&info, 0x5741, "BUTT");
    out_before_info = m->out.len;
    wb_elem_buf(&m->out, 0x1549A966, 4, &info);
    info_elem_size_len = (size_t)wb_size_len((uint64_t)info.len);
    m->duration_offset = out_before_info + 4 + info_elem_size_len + duration_in_info + 3;

    /* Tracks / TrackEntry */
    wb_uint_elem(&entry, 0xD7, 1);
    wb_uint_elem(&entry, 0x73C5, 1);
    wb_uint_elem(&entry, 0x83, 2);
    wb_uint_elem(&entry, 0x9C, 0);
    wb_str_elem(&entry, 0x22B59C, "und");
    wb_str_elem(&entry, 0x86, codec_id);
    if (priv_data != NULL && priv_len > 0) {
        wb_elem(&entry, 0x63A2, 1, priv_data, (size_t)priv_len);
    }
    if (codec_delay_ns > 0) {
        wb_uint_elem(&entry, 0x56AA, codec_delay_ns);
    }
    if (seek_preroll_ns > 0) {
        wb_uint_elem(&entry, 0x56BB, seek_preroll_ns);
    }
    if (default_duration_ns > 0) {
        wb_uint_elem(&entry, 0x23E383, default_duration_ns);
    }
    wb_float_elem(&audio, 0xB5, (double)samplerate);
    wb_uint_elem(&audio, 0x9F, (uint64_t)channels);
    if (bit_depth > 0) {
        wb_uint_elem(&audio, 0x6264, (uint64_t)bit_depth);
    }
    wb_elem_buf(&entry, 0xE1, 1, &audio);
    wb_elem_buf(&tracks, 0xAE, 1, &entry);
    wb_elem_buf(&m->out, 0x1654AE6B, 4, &tracks);

    free(ebml.data);
    free(info.data);
    free(tracks.data);
    free(entry.data);
    free(audio.data);

    if (m->out.err) {
        webm_mux_free(m);
        return NULL;
    }
    return m;
}

struct webm_mux *webm_mux_create_vorbis_ex(int samplerate, int channels,
                                           const unsigned char *ident, int ident_len,
                                           const unsigned char *comment, int comment_len,
                                           const unsigned char *setup, int setup_len,
                                           int is_webm)
{
    w_buf priv = {0};
    struct webm_mux *m;

    if (ident == NULL || comment == NULL || setup == NULL ||
        ident_len <= 0 || comment_len <= 0 || setup_len <= 0) {
        return NULL;
    }
    /* Vorbis CodecPrivate: Xiph lacing of ident, comment and setup packet. */
    wb_u8(&priv, 2);
    xiph_lace_size(&priv, (size_t)ident_len);
    xiph_lace_size(&priv, (size_t)comment_len);
    wb_put(&priv, ident, (size_t)ident_len);
    wb_put(&priv, comment, (size_t)comment_len);
    wb_put(&priv, setup, (size_t)setup_len);
    if (priv.err) {
        free(priv.data);
        return NULL;
    }
    m = webm_mux_create_generic_ex(samplerate, channels, "A_VORBIS",
                                   priv.data, (int)priv.len, is_webm,
                                   0, 0, 0, 0);
    free(priv.data);
    return m;
}

struct webm_mux *webm_mux_create(int samplerate, int channels,
                                 const unsigned char *ident, int ident_len,
                                 const unsigned char *comment, int comment_len,
                                 const unsigned char *setup, int setup_len)
{
    return webm_mux_create_vorbis_ex(samplerate, channels, ident, ident_len,
                                     comment, comment_len, setup, setup_len, 1);
}

struct webm_mux *webm_mux_create_opus_ex(int samplerate, int channels,
                                         const unsigned char *opus_head, int opus_head_len,
                                         int is_webm)
{
    uint64_t delay_ns = 0;
    if (opus_head != NULL && opus_head_len >= 12 && memcmp(opus_head, "OpusHead", 8) == 0) {
        uint32_t preskip = (uint32_t)opus_head[10] | ((uint32_t)opus_head[11] << 8);
        delay_ns = ((uint64_t)preskip * 1000000000ULL) / 48000ULL;
    }
    return webm_mux_create_generic_ex(samplerate, channels, "A_OPUS",
                                      opus_head, opus_head_len, is_webm,
                                      delay_ns, 80000000ULL, 0, 0);
}

struct webm_mux *webm_mux_create_opus(int samplerate, int channels,
                                      const unsigned char *opus_head, int opus_head_len)
{
    return webm_mux_create_opus_ex(samplerate, channels, opus_head, opus_head_len, 1);
}

struct webm_mux *webm_mux_create_flac_ex(int samplerate, int channels,
                                         const unsigned char *priv, int priv_len,
                                         int bit_depth, int is_webm)
{
    return webm_mux_create_generic_ex(samplerate, channels, "A_FLAC",
                                      priv, priv_len, is_webm, 0, 0, 0, bit_depth);
}

struct webm_mux *webm_mux_create_flac(int samplerate, int channels,
                                      const unsigned char *streaminfo, int streaminfo_len)
{
    return webm_mux_create_generic_ex(samplerate, channels, "A_FLAC",
                                      streaminfo, streaminfo_len, 1, 0, 0, 0, 0);
}

void webm_mux_free(struct webm_mux *m)
{
    if (m == NULL) {
        return;
    }
    free(m->out.data);
    free(m);
}

int webm_mux_add_packet(struct webm_mux *m, const unsigned char *data, int len,
                        int64_t granulepos)
{
    int64_t tc_ms;
    w_buf block = {0};

    if (m == NULL || data == NULL || len <= 0) {
        return 0;
    }

    /* libvorbis granulepos is the end PCM position of the packet.  The block
       timestamp is the start of the packet, i.e. the end position of the
       previous packet.  This keeps the first packet at 0 and the timeline
       continuous without needing the Vorbis blocksize tables. */
    if (m->last_tc < 0) {
        tc_ms = 0;
    }
    else {
        tc_ms = m->last_tc;
    }
    if (granulepos < 0) {
        m->last_tc = tc_ms;
    }
    else {
        int64_t end_ms = (granulepos * 1000 + m->samplerate / 2) / m->samplerate;
        if (end_ms < tc_ms) {
            end_ms = tc_ms;
        }
        m->last_tc = end_ms;
    }

    if (!m->cluster_open || tc_ms - m->cluster_start_ms >= WEBM_CLUSTER_MS) {
        /* Start a new Cluster with unknown size (live). */
        wb_id(&m->out, 0x1F43B675, 4);
        wb_unknown_size(&m->out);
        wb_uint_elem(&m->out, 0xE7, (uint64_t)tc_ms); /* Timecode */
        m->cluster_start_ms = tc_ms;
        m->cluster_open = 1;
    }

    /* SimpleBlock: track 1, relative timecode, keyframe flag. */
    {
        int64_t rel = tc_ms - m->cluster_start_ms;
        if (rel < 0) {
            rel = 0;
        }
        if (rel > 32000) {
            rel = 32000;
        }
        wb_u8(&block, 0x81);                 /* track number 1 as vint */
        wb_be(&block, (uint64_t)rel, 2);
        wb_u8(&block, 0x80);                 /* keyframe */
        wb_put(&block, data, (size_t)len);
        if (block.err) {
            free(block.data);
            return 1;
        }
        wb_elem(&m->out, 0xA3, 1, block.data, block.len);
        free(block.data);
    }

    return m->out.err ? 1 : 0;
}

int webm_mux_drain(struct webm_mux *m, char *out, int max_len)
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


int64_t webm_mux_get_last_tc_ms(struct webm_mux *m)
{
    if (m == NULL || m->last_tc < 0) return 0;
    return m->last_tc;
}

int webm_mux_write_duration(FILE *fd, struct webm_mux *m)
{
    unsigned char c[8];
    uint64_t bits;
    double dur_ms;
    long end_pos;

    if (fd == NULL || m == NULL) return -1;
    end_pos = ftell(fd);
    if (end_pos < 0) {
        if (fseek(fd, 0, SEEK_END) != 0) return -1;
        end_pos = ftell(fd);
    }
    if (end_pos < (long)(m->duration_offset + 8)) return -1;
    dur_ms = (double)(m->last_tc > 0 ? m->last_tc : 0);
    memcpy(&bits, &dur_ms, sizeof(bits));
    for (int i = 0; i < 8; i++) {
        c[i] = (unsigned char)((bits >> ((7 - i) * 8)) & 0xff);
    }
    if (fseek(fd, (long)m->duration_offset, SEEK_SET) != 0) return -1;
    if (fwrite(c, 1, 8, fd) != 8) return -1;
    fflush(fd);
    if (fseek(fd, end_pos, SEEK_SET) != 0) return -1;
    return 0;
}
