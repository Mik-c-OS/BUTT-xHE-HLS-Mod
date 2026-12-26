// vorbis encoding functions for butt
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

#include <string.h>
#include <stdlib.h>
#include <time.h>

#include "config.h"
#include "butt.h"
#include "cfg.h"
#include "vorbis_encode.h"
#include "webm_mux.h"

/* Some encoder DLLs (aoTuV and derivatives) accept qualities below 0.0.
   Probe once per process so the GUI only offers what the loaded DLL really
   supports.  libvorbisenc itself returns a negative value for unsupported
   quality settings. */
int vorbis_enc_quality_supported(float quality)
{
    static int checked = 0;
    static int supports_neg01 = 0;
    static int supports_neg015 = 0;
    static int supports_neg02 = 0;

    if (!checked) {
        vorbis_info vi;

        vorbis_info_init(&vi);
        supports_neg01 = (vorbis_encode_init_vbr(&vi, 2, 44100, -0.1f) == 0);
        vorbis_info_clear(&vi);

        vorbis_info_init(&vi);
        supports_neg015 = (vorbis_encode_init_vbr(&vi, 2, 44100, -0.15f) == 0);
        vorbis_info_clear(&vi);

        vorbis_info_init(&vi);
        supports_neg02 = (vorbis_encode_init_vbr(&vi, 2, 44100, -0.2f) == 0);
        vorbis_info_clear(&vi);

        checked = 1;
    }

    if (quality < -0.15f) {
        return supports_neg02;
    }
    if (quality < -0.1f) {
        return supports_neg015;
    }
    if (quality < 0.0f) {
        return supports_neg01;
    }
    return 1;
}

float vorbis_enc_min_quality(void)
{
    if (vorbis_enc_quality_supported(-0.2f)) {
        return -0.2f;
    }
    if (vorbis_enc_quality_supported(-0.15f)) {
        return -0.15f;
    }
    if (vorbis_enc_quality_supported(-0.1f)) {
        return -0.1f;
    }
    return 0.0f;
}

/* CBR/ABR bitrate limits of libvorbis for a channel count and sample rate.
   Returns 0 when CBR/ABR is not available at that rate (then VBR is used). */
static int vorbis_cbr_limits(int samplerate, int channel, int *min_kbps, int *max_kbps)
{
    int lo = 0, hi = 0;
    if (samplerate >= 32000) {
        if (samplerate == 32000) {
            lo = (channel == 1) ? 32 : 40;
            hi = (channel == 1) ? 176 : 320;
        }
        else if (samplerate == 44100 || samplerate == 48000) {
            lo = (channel == 1) ? 32 : 48;
            hi = (channel == 1) ? 224 : 500;
        }
        else {
            return 0;
        }
    }
    else if (samplerate >= 22050) {
        lo = 16;
        hi = (channel == 1) ? 80 : 176;
    }
    else if (samplerate >= 16000) {
        lo = (channel == 1) ? 16 : 24;
        hi = (channel == 1) ? 96 : 192;
    }
    else if (samplerate >= 11025) {
        lo = 16;
        hi = (channel == 1) ? 48 : 96;
    }
    else if (samplerate >= 8000) {
        lo = (channel == 1) ? 8 : 16;
        hi = (channel == 1) ? 40 : 80;
    }
    else {
        return 0;
    }
    if (min_kbps != NULL) *min_kbps = lo;
    if (max_kbps != NULL) *max_kbps = hi;
    return 1;
}

int vorbis_enc_cbr_bitrate_limits(int samplerate, int channel, int *min_kbps, int *max_kbps)
{
    return vorbis_cbr_limits(samplerate, channel, min_kbps, max_kbps);
}

/* Adapt Vorbis settings to values the loaded libvorbis can actually encode.
   Vorbis pages must never be blocked or reverted because of an unsupported
   sample-/bitrate combination: clamp bitrate/quality and use VBR when
   CBR/ABR is not available for the current samplerate. */
int vorbis_enc_adapt(vorbis_enc *vorbis)
{
    if (vorbis == NULL) {
        return 1;
    }
    int changed = 0;
    if (vorbis->channel < 1) {
        vorbis->channel = 1;
        changed = 1;
    }
    else if (vorbis->channel > 2) {
        vorbis->channel = 2;
        changed = 1;
    }
    if (vorbis->samplerate > 0 && vorbis->samplerate < 8000) {
        vorbis->samplerate = 8000;
        changed = 1;
    }
    else if (vorbis->samplerate > 96000) {
        vorbis->samplerate = 96000;
        changed = 1;
    }
    if (vorbis->bitrate_mode < 0 || vorbis->bitrate_mode > 2) {
        vorbis->bitrate_mode = 1;
        changed = 1;
    }
    float qmin = vorbis_enc_min_quality();
    if (vorbis->vbr_quality < qmin) {
        vorbis->vbr_quality = qmin;
        changed = 1;
    }
    else if (vorbis->vbr_quality > 1.0f) {
        vorbis->vbr_quality = 1.0f;
        changed = 1;
    }
    if (vorbis->bitrate_mode == 0 || vorbis->bitrate_mode == 2) {
        int lo = 0, hi = 0;
        if (!vorbis_cbr_limits(vorbis->samplerate, vorbis->channel, &lo, &hi)) {
            vorbis->bitrate_mode = 1;
            changed = 1;
        }
        else {
            if (vorbis->bitrate < lo) {
                vorbis->bitrate = lo;
                changed = 1;
            }
            else if (vorbis->bitrate > hi) {
                vorbis->bitrate = hi;
                changed = 1;
            }
        }
    }
    if (vorbis->vbr_min_bitrate < 0) {
        vorbis->vbr_min_bitrate = 0;
        changed = 1;
    }
    if (vorbis->vbr_max_bitrate < 0) {
        vorbis->vbr_max_bitrate = 0;
        changed = 1;
    }
    return changed;
}

static int vorbis_encode_try_init(vorbis_enc *vorbis)
{
    int ret;
    int min_bitrate = -1, nominal_bitrate = -1, max_bitrate = -1;

    if (vorbis->bitrate_mode == 0) {
        min_bitrate = vorbis->bitrate * 1000;
        nominal_bitrate = vorbis->bitrate * 1000;
        max_bitrate = vorbis->bitrate * 1000;
        ret = vorbis_encode_init(&(vorbis->vi), vorbis->channel, vorbis->samplerate,
                                 min_bitrate, nominal_bitrate, max_bitrate);
    }
    else if (vorbis->bitrate_mode == 2) {
        min_bitrate = -1;
        nominal_bitrate = vorbis->bitrate * 1000;
        max_bitrate = -1;
        ret = vorbis_encode_init(&(vorbis->vi), vorbis->channel, vorbis->samplerate,
                                 min_bitrate, nominal_bitrate, max_bitrate);
    }
    else {
        ret = vorbis_encode_init_vbr(&(vorbis->vi), vorbis->channel, vorbis->samplerate,
                                     vorbis->vbr_quality);
    }
    return ret;
}

int vorbis_enc_init(vorbis_enc *vorbis)
{
    int ret;

    vorbis_enc_adapt(vorbis);

    vorbis_info_init(&(vorbis->vi));

    vorbis->os.body_data = NULL;
    vorbis->header_written = 0;
    vorbis->webm = NULL;

    ret = vorbis_encode_try_init(vorbis);
    if (ret != 0) {
        /* Fallback: VBR is supported for every rate in 8..96 kHz. */
        vorbis_info_clear(&(vorbis->vi));
        vorbis_info_init(&(vorbis->vi));
        vorbis->bitrate_mode = 1;
        float qmin = vorbis_enc_min_quality();
        if (vorbis->vbr_quality < qmin) vorbis->vbr_quality = qmin;
        if (vorbis->vbr_quality > 1.0f) vorbis->vbr_quality = 1.0f;
        ret = vorbis_encode_init_vbr(&(vorbis->vi), vorbis->channel, vorbis->samplerate,
                                     vorbis->vbr_quality);
        if (ret != 0) {
            vorbis_info_clear(&(vorbis->vi));
            vorbis_info_init(&(vorbis->vi));
            vorbis->channel = (vorbis->channel < 1) ? 1 : ((vorbis->channel > 2) ? 2 : vorbis->channel);
            if (vorbis->samplerate < 8000) vorbis->samplerate = 8000;
            if (vorbis->samplerate > 96000) vorbis->samplerate = 96000;
            vorbis->vbr_quality = 0.4f;
            ret = vorbis_encode_init_vbr(&(vorbis->vi), vorbis->channel, vorbis->samplerate,
                                         vorbis->vbr_quality);
            if (ret != 0) {
                vorbis_info_clear(&(vorbis->vi));
                return ret;
            }
        }
    }

    vorbis_comment_init(&(vorbis->vc));
    vorbis_comment_add_tag(&(vorbis->vc), "ENCODER", BUTT_PRODUCT_STRING);

    vorbis_analysis_init(&(vorbis->vd), &(vorbis->vi));
    vorbis_block_init(&(vorbis->vd), &(vorbis->vb));

    return 0;
}

// This function needs to be called before
// every connection
void vorbis_enc_write_header(vorbis_enc *vorbis)
{
    ogg_packet header;
    ogg_packet header_comm;
    ogg_packet header_code;

    ogg_stream_init(&(vorbis->os), rand());

    vorbis_analysis_headerout(&(vorbis->vd), &(vorbis->vc), &header, &header_comm, &header_code);

    ogg_stream_packetin(&(vorbis->os), &header);
    ogg_stream_packetin(&(vorbis->os), &header_comm);
    ogg_stream_packetin(&(vorbis->os), &header_code);

    if (vorbis->webm != NULL) {
        webm_mux_free(vorbis->webm);
        vorbis->webm = NULL;
    }
    if (vorbis->webm_mode) {
        vorbis->header_written = 0;
        vorbis->webm = webm_mux_create_vorbis_ex(vorbis->vi.rate, vorbis->vi.channels,
                                       header.packet, (int)header.bytes,
                                       header_comm.packet, (int)header_comm.bytes,
                                       header_code.packet, (int)header_code.bytes,
                                       !vorbis->webm_mkv);
    }
}

int vorbis_enc_reinit(vorbis_enc *vorbis)
{
    if (vorbis != NULL) {
        vorbis_enc_close(vorbis);
        return vorbis_enc_init(vorbis);
    }
    return 1;
}

int vorbis_enc_encode(vorbis_enc *vorbis, float *pcm_buf, char *enc_buf, int size)
{
    int i, result;
    int flush;
    int eos = 0;
    int w = 0;
    int n;
    float **vorbis_buf;

    flush = !size;

    if (vorbis->header_written == 0) {
        if (vorbis->webm_mode) {
            if (vorbis->webm != NULL) {
                while (w < 131072 &&
                       (n = webm_mux_drain(vorbis->webm, enc_buf + w, 131072 - w)) > 0) {
                    w += n;
                }
            }
        }
        else {
            while (ogg_stream_flush(&(vorbis->os), &(vorbis->og)) != 0) {
                memcpy(enc_buf + w, vorbis->og.header, (size_t)vorbis->og.header_len);
                w += vorbis->og.header_len;
                memcpy(enc_buf + w, vorbis->og.body, (size_t)vorbis->og.body_len);
                w += vorbis->og.body_len;
            }
        }
        vorbis->header_written = 1;
    }

    if (flush == 1) {
        vorbis_analysis_wrote(&(vorbis->vd), 0);
    }
    else {
        vorbis_buf = vorbis_analysis_buffer(&(vorbis->vd), size);

        // deinterlace audio data
        // stereo
        if (vorbis->channel == 2) {
            for (i = 0; i < size; i++) {
                vorbis_buf[0][i] = pcm_buf[i * 2];
                vorbis_buf[1][i] = pcm_buf[i * 2 + 1];
            }
        } // mono
        else {
            for (i = 0; i < size; i++) {
                vorbis_buf[0][i] = pcm_buf[i];
            }
        }

        vorbis_analysis_wrote(&(vorbis->vd), size);
    }

    while (vorbis_analysis_blockout(&(vorbis->vd), &(vorbis->vb)) == 1) {
        vorbis_analysis(&(vorbis->vb), NULL);
        vorbis_bitrate_addblock(&(vorbis->vb));

        while (vorbis_bitrate_flushpacket(&(vorbis->vd), &(vorbis->op))) {
            if (vorbis->webm_mode) {
                if (vorbis->webm != NULL) {
                    if (webm_mux_add_packet(vorbis->webm, vorbis->op.packet,
                                            (int)vorbis->op.bytes,
                                            vorbis->op.granulepos) != 0) {
                        return w;
                    }
                    while (w < 131072 &&
                           (n = webm_mux_drain(vorbis->webm, enc_buf + w, 131072 - w)) > 0) {
                        w += n;
                    }
                }
                continue;
            }

            /* weld the packet into the bitstream */
            ogg_stream_packetin(&(vorbis->os), &(vorbis->op));

            /* write out pages (if any) */
            while (!eos) {
                result = ogg_stream_pageout(&(vorbis->os), &(vorbis->og));
                if (result == 0) {
                    break;
                }

                memcpy(enc_buf + w, vorbis->og.header, vorbis->og.header_len);
                w += vorbis->og.header_len;
                memcpy(enc_buf + w, vorbis->og.body, vorbis->og.body_len);
                w += vorbis->og.body_len;
                eos = ogg_page_eos(&(vorbis->og));
            }
        }
    }

    return w;
}

int vorbis_enc_get_samplerate(vorbis_enc *vorbis)
{
    return vorbis->vi.rate;
}

void vorbis_enc_close(vorbis_enc *vorbis)
{
    if (vorbis->webm != NULL) {
        webm_mux_free(vorbis->webm);
        vorbis->webm = NULL;
    }
    if (vorbis->os.body_data != NULL) {
        ogg_stream_clear(&(vorbis->os));
    }

    vorbis_block_clear(&(vorbis->vb));
    vorbis_dsp_clear(&(vorbis->vd));
    vorbis_comment_clear(&(vorbis->vc));
    vorbis_info_clear(&(vorbis->vi));
}
