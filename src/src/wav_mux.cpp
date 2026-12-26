// wav_mux.cpp - live WAV (PCM/float) muxer and IMA-ADPCM block encoder
//
// Experimental uncompressed WAV streaming plus IMA-ADPCM WAV recording.
// IMA-ADPCM only (WAVE format tag 0x0011), never Microsoft ADPCM (0x0002).

#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <samplerate.h>
#endif

#include "wav_mux.h"
#include "wav_header.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <mmsystem.h>
#include <mmreg.h>
#include <msacm.h>
#endif

static void put_u16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)((v >> 8) & 0xFF);
}

static void put_u32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)((v >> 8) & 0xFF);
    p[2] = (uint8_t)((v >> 16) & 0xFF);
    p[3] = (uint8_t)((v >> 24) & 0xFF);
}

static int wav_sample_bytes(short bit_depth, int float32)
{
    if (float32) {
        return 4;
    }
    switch (bit_depth) {
    case 8:
    case 16:
    case 24:
    case 32:
        return bit_depth / 8;
    default:
        return 0;
    }
}

int wav_mux_build_stream_header(uint8_t *out, int out_size, short channels,
                                int samplerate, short bit_depth, int float32)
{
    int bytes_per_sample = wav_sample_bytes(bit_depth, float32);
    int block_align;
    uint32_t byte_rate;
    uint16_t fmt_tag;

    if (out == NULL || out_size < WAV_HDR_SIZE || channels < 1 || samplerate <= 0 ||
        bytes_per_sample == 0) {
        return -1;
    }

    block_align = channels * bytes_per_sample;
    byte_rate = (uint32_t)((uint64_t)samplerate * (uint64_t)block_align);
    fmt_tag = float32 ? 3 : 1;

    memcpy(out + 0, "RIFF", 4);
    put_u32(out + 4, 0xFFFFFFFFu); /* unknown stream length */
    memcpy(out + 8, "WAVE", 4);
    memcpy(out + 12, "fmt ", 4);
    put_u32(out + 16, 16);
    put_u16(out + 20, fmt_tag);
    put_u16(out + 22, (uint16_t)channels);
    put_u32(out + 24, (uint32_t)samplerate);
    put_u32(out + 28, byte_rate);
    put_u16(out + 32, (uint16_t)block_align);
    put_u16(out + 34, (uint16_t)(bytes_per_sample * 8));
    memcpy(out + 36, "data", 4);
    put_u32(out + 40, 0xFFFFFFFFu); /* unknown data length */
    return WAV_HDR_SIZE;
}

size_t wav_mux_convert_samples(const float *in, uint32_t samples,
                               short bit_depth, int float32, uint8_t *out)
{
    if (in == NULL || out == NULL) {
        return 0;
    }
    if (float32) {
        memcpy(out, in, (size_t)samples * sizeof(float));
        return (size_t)samples * 4;
    }
    if (bit_depth == 8) {
        for (uint32_t i = 0; i < samples; i++) {
            float s = in[i];
            if (s > 1.0f) {
                s = 1.0f;
            }
            if (s < -1.0f) {
                s = -1.0f;
            }
            int v = (int)lroundf((s + 1.0f) * 127.5f);
            if (v < 0) {
                v = 0;
            }
            if (v > 255) {
                v = 255;
            }
            out[i] = (uint8_t)v;
        }
        return samples;
    }
    if (bit_depth == 16) {
        for (uint32_t i = 0; i < samples; i++) {
            float s = in[i];
            int v = (int)lroundf(s * 32767.0f);
            if (v > 32767) {
                v = 32767;
            }
            if (v < -32768) {
                v = -32768;
            }
            put_u16(out + (size_t)i * 2, (uint16_t)(int16_t)v);
        }
        return (size_t)samples * 2;
    }
    if (bit_depth == 24) {
        for (uint32_t i = 0; i < samples; i++) {
            float s = in[i];
            int v = (int)lroundf(s * 8388607.0f);
            if (v > 8388607) {
                v = 8388607;
            }
            if (v < -8388608) {
                v = -8388608;
            }
            uint32_t uv = (uint32_t)v;
            out[(size_t)i * 3 + 0] = (uint8_t)(uv & 0xFF);
            out[(size_t)i * 3 + 1] = (uint8_t)((uv >> 8) & 0xFF);
            out[(size_t)i * 3 + 2] = (uint8_t)((uv >> 16) & 0xFF);
        }
        return (size_t)samples * 3;
    }
    if (bit_depth == 32) {
        for (uint32_t i = 0; i < samples; i++) {
            double s = (double)in[i];
            double scaled = s * 2147483647.0;
            if (scaled > 2147483647.0) {
                scaled = 2147483647.0;
            }
            if (scaled < -2147483648.0) {
                scaled = -2147483648.0;
            }
            int64_t v = (int64_t)llround(scaled);
            put_u32(out + (size_t)i * 4, (uint32_t)(int32_t)v);
        }
        return (size_t)samples * 4;
    }
    return 0;
}

/* ---------------------------------------------------------------------- */
/* IMA-ADPCM                                                              */
/* ---------------------------------------------------------------------- */

static const int ima_index_table[16] = {
    -1, -1, -1, -1, 2, 4, 6, 8,
    -1, -1, -1, -1, 2, 4, 6, 8
};

static const int ima_step_table[89] = {
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17,
    19, 21, 23, 25, 28, 31, 34, 37, 41, 45,
    50, 55, 60, 66, 73, 80, 88, 97, 107, 118,
    130, 143, 157, 173, 190, 209, 230, 253, 279, 307,
    337, 371, 408, 449, 494, 544, 598, 658, 724, 796,
    876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066,
    2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358,
    5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899,
    15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767
};

static int16_t float_to_i16(float s)
{
    int v;
    if (s > 1.0f) {
        s = 1.0f;
    }
    if (s < -1.0f) {
        s = -1.0f;
    }
    v = (int)lroundf(s * 32767.0f);
    if (v > 32767) {
        v = 32767;
    }
    if (v < -32768) {
        v = -32768;
    }
    return (int16_t)v;
}

void wav_ima_init(wav_ima_t *st, int channels, int samplerate)
{
    memset(st, 0, sizeof(*st));
    st->channels = channels;
    st->samplerate = samplerate;
    if (channels < 1 || channels > WAV_IMA_MAX_CHANNELS) {
        st->channels = 2;
    }
    st->block_align = WAV_IMA_BLOCK_ALIGN_PER_CHANNEL * st->channels;
    st->samples_per_block = WAV_IMA_SAMPLES_PER_BLOCK;
    st->pending = (int16_t *)calloc((size_t)st->samples_per_block * (size_t)st->channels,
                                    sizeof(int16_t));
    st->pending_frames = 0;
    st->total_frames = 0;
    st->blocks_written = 0;
}

void wav_ima_free(wav_ima_t *st)
{
    if (st != NULL) {
        free(st->pending);
        st->pending = NULL;
    }
}

void wav_ima_reset_file(wav_ima_t *st)
{
    st->pending_frames = 0;
    st->total_frames = 0;
    st->blocks_written = 0;
}

int wav_ima_write_header(FILE *fd, wav_ima_t *st)
{
    uint8_t hdr[WAV_IMA_HEADER_SIZE];
    uint64_t data_bytes = st->blocks_written * (uint64_t)st->block_align;
    uint32_t data_size = data_bytes > 0xFFFFFFFFull ? 0xFFFFFFFFu : (uint32_t)data_bytes;
    uint32_t fact_samples = st->total_frames;
    uint32_t riff_size = (uint32_t)(data_size >= 0xFFFFFFF4u ? 0xFFFFFFFFu : data_size + 52u);
    uint32_t avg_bytes = (uint32_t)(((uint64_t)st->samplerate * (uint64_t)st->block_align) /
                                    (uint64_t)st->samples_per_block);
    size_t written;

    memset(hdr, 0, sizeof(hdr));
    memcpy(hdr + 0, "RIFF", 4);
    put_u32(hdr + 4, riff_size);
    memcpy(hdr + 8, "WAVE", 4);

    memcpy(hdr + 12, "fmt ", 4);
    put_u32(hdr + 16, 20);
    put_u16(hdr + 20, 0x0011); /* WAVE_FORMAT_IMA_ADPCM (never 0x0002) */
    put_u16(hdr + 22, (uint16_t)st->channels);
    put_u32(hdr + 24, (uint32_t)st->samplerate);
    put_u32(hdr + 28, avg_bytes);
    put_u16(hdr + 32, (uint16_t)st->block_align);
    put_u16(hdr + 34, 4); /* bits per sample */
    put_u16(hdr + 36, 2); /* cbSize */
    put_u16(hdr + 38, (uint16_t)st->samples_per_block);

    memcpy(hdr + 40, "fact", 4);
    put_u32(hdr + 44, 4);
    put_u32(hdr + 48, fact_samples);

    memcpy(hdr + 52, "data", 4);
    put_u32(hdr + 56, data_size);

    rewind(fd);
    written = fwrite(hdr, 1, sizeof(hdr), fd);
    fflush(fd);
    fseek(fd, 0, SEEK_END);
    return written == sizeof(hdr) ? 0 : -1;
}

/* Encode one full block of samples_per_block interleaved int16 PCM frames. */
static void wav_ima_encode_block(const wav_ima_t *st, const int16_t *pcm, uint8_t *out)
{
    const int channels = st->channels;
    const uint32_t frames = (uint32_t)st->samples_per_block;
    uint32_t nibbles = frames - 1;
    uint32_t nib_bytes = (nibbles + 1) / 2;
    uint8_t nib[WAV_IMA_MAX_CHANNELS][(WAV_IMA_SAMPLES_PER_BLOCK + 1) / 2];
    uint8_t *p = out;

    for (int ch = 0; ch < channels; ch++) {
        int predictor = pcm[ch];
        int index = 0;

        *p++ = (uint8_t)(predictor & 0xFF);
        *p++ = (uint8_t)((predictor >> 8) & 0xFF);
        *p++ = (uint8_t)index;
        *p++ = 0;

        memset(nib[ch], 0, sizeof(nib[ch]));
        for (uint32_t i = 0; i < nibbles; i++) {
            int sample = pcm[(size_t)(i + 1) * channels + ch];
            int diff = sample - predictor;
            int code = 0;
            int step = ima_step_table[index];
            int delta;
            uint32_t bitpos = i;

            if (diff < 0) {
                code = 8;
                diff = -diff;
            }
            delta = step >> 3;
            if (diff >= step) {
                code |= 4;
                diff -= step;
                delta += step;
            }
            if (diff >= (step >> 1)) {
                code |= 2;
                diff -= step >> 1;
                delta += step >> 1;
            }
            if (diff >= (step >> 2)) {
                code |= 1;
                delta += step >> 2;
            }
            if (code & 8) {
                predictor -= delta;
            }
            else {
                predictor += delta;
            }
            if (predictor > 32767) {
                predictor = 32767;
            }
            if (predictor < -32768) {
                predictor = -32768;
            }
            index += ima_index_table[code];
            if (index < 0) {
                index = 0;
            }
            if (index > 88) {
                index = 88;
            }

            if ((bitpos & 1) == 0) {
                nib[ch][bitpos >> 1] = (uint8_t)(code & 0x0F);
            }
            else {
                nib[ch][bitpos >> 1] |= (uint8_t)((code & 0x0F) << 4);
            }
        }
    }

    if (channels == 1) {
        memcpy(p, nib[0], nib_bytes);
    }
    else {
        /* Stereo IMA ADPCM: alternate 4-byte (8 nibble) words per channel. */
        uint32_t groups = nib_bytes / 4;
        for (uint32_t g = 0; g < groups; g++) {
            memcpy(p, nib[0] + (size_t)g * 4, 4);
            p += 4;
            memcpy(p, nib[1] + (size_t)g * 4, 4);
            p += 4;
        }
    }
}

static size_t wav_ima_encode_one_block(wav_ima_t *st, uint8_t *out, size_t out_cap)
{
    if (out == NULL || out_cap < (size_t)st->block_align || st->pending == NULL) {
        return 0;
    }
    wav_ima_encode_block(st, st->pending, out);
    st->pending_frames = 0;
    st->blocks_written++;
    return (size_t)st->block_align;
}

size_t wav_ima_encode_frames(wav_ima_t *st, const float *in, uint32_t frames,
                             uint8_t *out, size_t out_cap)
{
    size_t written = 0;
    const int channels = st->channels;

    if (st == NULL || in == NULL || out == NULL || st->pending == NULL) {
        return 0;
    }

    for (uint32_t f = 0; f < frames; f++) {
        for (int ch = 0; ch < channels; ch++) {
            int16_t v = float_to_i16(in[(size_t)f * channels + ch]);
            st->pending[(size_t)st->pending_frames * channels + ch] = v;
            st->last[ch] = v;
        }
        st->pending_frames++;
        st->total_frames++;
        if (st->pending_frames >= (uint32_t)st->samples_per_block) {
            size_t n = wav_ima_encode_one_block(st, out + written, out_cap - written);
            if (n == 0) {
                return written;
            }
            written += n;
        }
    }
    return written;
}

size_t wav_ima_flush(wav_ima_t *st, uint8_t *out, size_t out_cap)
{
    if (st == NULL || out == NULL || st->pending == NULL || st->pending_frames == 0) {
        return 0;
    }
    for (uint32_t f = st->pending_frames; f < (uint32_t)st->samples_per_block; f++) {
        for (int ch = 0; ch < st->channels; ch++) {
            st->pending[(size_t)f * st->channels + ch] = st->last[ch];
        }
    }
    st->pending_frames = 0;
    if (out_cap < (size_t)st->block_align) {
        return 0;
    }
    wav_ima_encode_block(st, st->pending, out);
    st->blocks_written++;
    return (size_t)st->block_align;
}


/* ---------------------------------------------------------------------- */
/* Generic WAV header helpers                                              */
/* ---------------------------------------------------------------------- */

static size_t wav_build_header_generic(uint8_t *out, size_t out_cap,
                                       uint16_t tag, int channels, int samplerate,
                                       int avg_bytes, int block_align, int bits,
                                       const uint8_t *extra, int extra_len,
                                       int streaming, uint32_t total_frames,
                                       uint64_t data_bytes, int have_fact)
{
    size_t p = 0;
    uint32_t fmt_size = (uint32_t)(16 + (extra_len > 0 ? 2 + extra_len : 0));
    size_t total = 12 + 8 + fmt_size + (have_fact ? 12 : 0) + 8;
    uint32_t riff_size;
    uint32_t data_size32;

    if (out == NULL || out_cap < total) {
        return 0;
    }
    if (block_align <= 0) {
        block_align = 1;
    }
    if (avg_bytes <= 0) {
        avg_bytes = samplerate * block_align;
    }
    data_size32 = streaming ? 0xFFFFFFFFu
                            : (data_bytes > 0xFFFFFFFFull ? 0xFFFFFFFFu : (uint32_t)data_bytes);
    if (streaming) {
        riff_size = 0xFFFFFFFFu;
    }
    else {
        uint64_t r = (uint64_t)total - 8 + data_bytes;
        riff_size = r > 0xFFFFFFFFull ? 0xFFFFFFFFu : (uint32_t)r;
    }

    memcpy(out + p, "RIFF", 4); p += 4;
    put_u32(out + p, riff_size); p += 4;
    memcpy(out + p, "WAVE", 4); p += 4;

    memcpy(out + p, "fmt ", 4); p += 4;
    put_u32(out + p, fmt_size); p += 4;
    put_u16(out + p, tag); p += 2;
    put_u16(out + p, (uint16_t)channels); p += 2;
    put_u32(out + p, (uint32_t)samplerate); p += 4;
    put_u32(out + p, (uint32_t)avg_bytes); p += 4;
    put_u16(out + p, (uint16_t)block_align); p += 2;
    put_u16(out + p, (uint16_t)bits); p += 2;
    if (extra_len > 0) {
        put_u16(out + p, (uint16_t)extra_len); p += 2;
        memcpy(out + p, extra, (size_t)extra_len); p += (size_t)extra_len;
    }

    if (have_fact) {
        memcpy(out + p, "fact", 4); p += 4;
        put_u32(out + p, 4); p += 4;
        put_u32(out + p, streaming ? 0u : total_frames); p += 4;
    }

    memcpy(out + p, "data", 4); p += 4;
    put_u32(out + p, data_size32); p += 4;
    return p;
}

static int wav_write_header_buf(FILE *fd, const uint8_t *hdr, size_t len)
{
    if (fd == NULL || hdr == NULL || len == 0) {
        return -1;
    }
    rewind(fd);
    size_t n = fwrite(hdr, 1, len, fd);
    fflush(fd);
    fseek(fd, 0, SEEK_END);
    return n == len ? 0 : -1;
}

int wav_ima_build_stream_header(uint8_t *out, int out_size, int channels, int samplerate)
{
    int block_align;
    int avg_bytes;
    uint8_t extra[2];
    size_t n;

    if (channels < 1 || channels > WAV_IMA_MAX_CHANNELS || samplerate <= 0) {
        return -1;
    }
    block_align = WAV_IMA_BLOCK_ALIGN_PER_CHANNEL * channels;
    avg_bytes = (int)(((uint64_t)samplerate * (uint64_t)block_align) /
                      (uint64_t)WAV_IMA_SAMPLES_PER_BLOCK);
    put_u16(extra, (uint16_t)WAV_IMA_SAMPLES_PER_BLOCK);
    n = wav_build_header_generic(out, (size_t)out_size, 0x0011, channels, samplerate,
                                 avg_bytes, block_align, 4, extra, 2, 1, 0, 0, 1);
    return n > 0 ? (int)n : -1;
}

/* ---------------------------------------------------------------------- */
/* ACM backed codecs (Windows): MS-ADPCM, A-law, u-law, GSM 6.10           */
/* ---------------------------------------------------------------------- */

#ifdef _WIN32

static int wav_acm_open_stream(wav_acm_t *st)
{
    WAVEFORMATEX *src = (WAVEFORMATEX *)st->src_fmt;
    WAVEFORMATEX *dst = (WAVEFORMATEX *)st->dst_fmt;
    HACMSTREAM has = NULL;
    MMRESULT r;

    if (src == NULL || dst == NULL) {
        return -1;
    }
    r = acmStreamOpen(&has, NULL, src, dst, NULL, 0, 0, 0);
    if (r != MMSYSERR_NOERROR) {
        return -1;
    }
    st->has = (void *)has;
    return 0;
}

static void wav_acm_close_stream(wav_acm_t *st)
{
    if (st->has != NULL) {
#ifdef _WIN32
        acmStreamClose((HACMSTREAM)st->has, 0);
#endif
        st->has = NULL;
    }
}

static int wav_acm_try_rate(wav_acm_t *st, WORD tag, int out_channels, int samplerate)
{
    WAVEFORMATEX src;
    WAVEFORMATEX *dst = (WAVEFORMATEX *)st->dst_fmt;
    DWORD max_size = 0;
    MMRESULT r;

    memset(&src, 0, sizeof(src));
    src.wFormatTag = WAVE_FORMAT_PCM;
    src.nChannels = (WORD)out_channels;
    src.nSamplesPerSec = (DWORD)samplerate;
    src.wBitsPerSample = 16;
    src.nBlockAlign = (WORD)(out_channels * 2);
    src.nAvgBytesPerSec = (DWORD)(samplerate * src.nBlockAlign);
    src.cbSize = 0;
    memcpy(st->src_fmt, &src, sizeof(src));

    acmMetrics(NULL, ACM_METRIC_MAX_SIZE_FORMAT, &max_size);
    if (max_size < 128) {
        max_size = 256;
    }
    memset(dst, 0, max_size);
    dst->wFormatTag = tag;
    dst->nChannels = (WORD)out_channels;
    dst->nSamplesPerSec = (DWORD)samplerate;
    dst->wBitsPerSample = 0;
    r = acmFormatSuggest(NULL, &src, dst, max_size,
                         ACM_FORMATSUGGESTF_WFORMATTAG | ACM_FORMATSUGGESTF_NCHANNELS |
                         ACM_FORMATSUGGESTF_NSAMPLESPERSEC);
    if (r != MMSYSERR_NOERROR) {
        return -1;
    }
    st->format_tag = dst->wFormatTag;
    st->channels = dst->nChannels;
    st->samplerate = (int)dst->nSamplesPerSec;
    st->block_align = dst->nBlockAlign > 0 ? dst->nBlockAlign : 1;
    st->avg_bytes_per_sec = (int)dst->nAvgBytesPerSec;
    st->bits_per_sample = dst->wBitsPerSample;
    st->cb_size = dst->cbSize;
    st->fmt_len = (dst->cbSize > 0 ? 18 : 16) + (int)dst->cbSize;
    if (st->fmt_len > (int)sizeof(st->fmt) || max_size < (DWORD)st->fmt_len) {
        return -1;
    }
    memcpy(st->fmt, dst, (size_t)st->fmt_len);

    st->frames_per_block = 1;
    st->max_block_bytes = (int)dst->nBlockAlign > 0 ? (int)dst->nBlockAlign : 4096;
    if (dst->cbSize >= 2) {
        const uint8_t *ex = (const uint8_t *)dst + sizeof(WAVEFORMATEX);
        int spb = 0;
        if (dst->wFormatTag == 0x0031) {
            spb = ex[0] | (ex[1] << 8);
        }
        else if (dst->wFormatTag == 0x0002) {
            spb = ex[0] | (ex[1] << 8);
        }
        if (spb > 0) {
            st->frames_per_block = spb;
        }
    }
    if (st->max_block_bytes < 4096) {
        st->max_block_bytes = 4096;
    }
    if (wav_acm_open_stream(st) != 0) {
        return -1;
    }
    return 0;
}

int wav_acm_init(wav_acm_t *st, int codec, int channels, int samplerate)
{
    WORD tag;
    DWORD max_size = 0;
    int out_channels;
    int rates[8];
    int nrates = 0;
    int ok = 0;

    if (st == NULL) {
        return -1;
    }
    memset(st, 0, sizeof(*st));
    if (channels < 1 || channels > 2 || samplerate <= 0) {
        return -1;
    }
    switch (codec) {
    case WAV_CODEC_MS_ADPCM: tag = 0x0002; break;
    case WAV_CODEC_ALAW:     tag = 0x0006; break;
    case WAV_CODEC_ULAW:     tag = 0x0007; break;
    case WAV_CODEC_GSM610:   tag = 0x0031; break;
    default: return -1;
    }

    st->codec = codec;
    st->src_channels = channels;
    st->channels = (codec == WAV_CODEC_GSM610) ? 1 : channels;
    st->in_samplerate = samplerate;
    out_channels = st->channels;

    acmMetrics(NULL, ACM_METRIC_MAX_SIZE_FORMAT, &max_size);
    if (max_size < 128) {
        max_size = 256;
    }
    st->src_fmt = calloc(1, sizeof(WAVEFORMATEX));
    st->dst_fmt = calloc(1, max_size);
    if (st->src_fmt == NULL || st->dst_fmt == NULL) {
        wav_acm_free(st);
        return -1;
    }

    rates[nrates++] = samplerate;
    if (codec == WAV_CODEC_GSM610) {
        static const int fallback[] = {44100, 32000, 24000, 22050, 16000, 11025, 8000};
        for (size_t i = 0; i < sizeof(fallback) / sizeof(fallback[0]); i++) {
            if (fallback[i] != samplerate && nrates < (int)(sizeof(rates) / sizeof(rates[0]))) {
                rates[nrates++] = fallback[i];
            }
        }
    }
    for (int i = 0; i < nrates; i++) {
        if (wav_acm_try_rate(st, tag, out_channels, rates[i]) == 0) {
            ok = 1;
            break;
        }
        wav_acm_close_stream(st);
    }
    if (!ok) {
        wav_acm_free(st);
        return -1;
    }

    st->pending_cap = (uint32_t)st->frames_per_block + 4096;
    st->pending = (int16_t *)calloc((size_t)st->pending_cap * (size_t)out_channels,
                                    sizeof(int16_t));
    if (st->pending == NULL) {
        wav_acm_free(st);
        return -1;
    }
    if (st->samplerate != st->in_samplerate) {
        int err = 0;
        st->rs_state = (void *)src_new(SRC_SINC_FASTEST, out_channels, &err);
        if (st->rs_state == NULL) {
            wav_acm_free(st);
            return -1;
        }
    }
    return 0;
}

void wav_acm_free(wav_acm_t *st)
{
    if (st == NULL) {
        return;
    }
    wav_acm_close_stream(st);
    if (st->rs_state != NULL) {
        src_delete((SRC_STATE *)st->rs_state);
        st->rs_state = NULL;
    }
    free(st->src_fmt);
    free(st->dst_fmt);
    free(st->pending);
    st->src_fmt = NULL;
    st->dst_fmt = NULL;
    st->pending = NULL;
}

static size_t wav_acm_convert_block(wav_acm_t *st, const int16_t *pcm, int frames,
                                    uint8_t *out, int out_cap)
{
    ACMSTREAMHEADER h;
    HACMSTREAM has = (HACMSTREAM)st->has;
    MMRESULT r;
    DWORD in_bytes = (DWORD)((size_t)frames * (size_t)st->channels * sizeof(int16_t));
    uint8_t *dst;
    DWORD dst_cap = (DWORD)(in_bytes + 4096);
    size_t produced;

    if (has == NULL || st->src_fmt == NULL || st->dst_fmt == NULL) {
        return 0;
    }
    dst = (uint8_t *)malloc(dst_cap);
    if (dst == NULL) {
        return 0;
    }
    memset(&h, 0, sizeof(h));
    h.cbStruct = sizeof(h);
    h.pbSrc = (LPBYTE)pcm;
    h.cbSrcLength = in_bytes;
    h.pbDst = (LPBYTE)dst;
    h.cbDstLength = dst_cap;

    r = acmStreamPrepareHeader(has, &h, 0);
    if (r != MMSYSERR_NOERROR) {
        free(dst);
        return 0;
    }
    r = acmStreamConvert(has, &h, 0);
    produced = (r == MMSYSERR_NOERROR) ? h.cbDstLengthUsed : 0;
    acmStreamUnprepareHeader(has, &h, 0);
    if (produced > 0 && produced <= (size_t)out_cap) {
        memcpy(out, dst, produced);
    }
    else {
        produced = 0;
    }
    free(dst);
    return produced;
}

static int wav_acm_pending_reserve(wav_acm_t *st, uint32_t add_frames)
{
    if (st->pending_frames + add_frames > st->pending_cap) {
        uint32_t new_cap = (st->pending_frames + add_frames) + 4096;
        int16_t *np = (int16_t *)realloc(st->pending,
                                         (size_t)new_cap * (size_t)st->channels * sizeof(int16_t));
        if (np == NULL) {
            return -1;
        }
        st->pending = np;
        st->pending_cap = new_cap;
    }
    return 0;
}

static int wav_acm_pcm_to_pending(wav_acm_t *st, const float *in, uint32_t frames)
{
    int ch_in = st->src_channels;
    int ch_out = st->channels;

    if (st->rs_state != NULL) {
        SRC_STATE *rs = (SRC_STATE *)st->rs_state;
        SRC_DATA sd;
        float *fin = (float *)malloc((size_t)frames * (size_t)ch_out * sizeof(float));
        uint32_t out_cap_frames;
        float *fout;
        int used_total = 0;
        if (fin == NULL) {
            return -1;
        }
        for (uint32_t f = 0; f < frames; f++) {
            if (ch_out == 1) {
                float s = (ch_in == 1) ? in[f]
                                       : 0.5f * (in[(size_t)f * 2] + in[(size_t)f * 2 + 1]);
                fin[f] = s;
            }
            else {
                for (int c = 0; c < ch_out; c++) {
                    fin[(size_t)f * (size_t)ch_out + (size_t)c] =
                        (c < ch_in) ? in[(size_t)f * (size_t)ch_in + (size_t)c] : 0.0f;
                }
            }
        }
        out_cap_frames = (uint32_t)(((double)frames * (double)st->samplerate /
                                     (double)st->in_samplerate) + 512.0);
        fout = (float *)malloc((size_t)out_cap_frames * (size_t)ch_out * sizeof(float));
        if (fout == NULL) {
            free(fin);
            return -1;
        }
        double ratio_in = (double)st->in_samplerate;
        while (used_total < (int)frames) {
            memset(&sd, 0, sizeof(sd));
            sd.data_in = fin + (size_t)used_total * (size_t)ch_out;
            sd.input_frames = frames - (uint32_t)used_total;
            sd.data_out = fout;
            sd.output_frames = out_cap_frames;
            sd.src_ratio = (double)st->samplerate / ratio_in;
            sd.end_of_input = 0;
            if (src_process(rs, &sd) != 0) {
                break;
            }
            if (sd.output_frames_gen > 0) {
                if (wav_acm_pending_reserve(st, (uint32_t)sd.output_frames_gen) != 0) {
                    break;
                }
                for (long i = 0; i < sd.output_frames_gen; i++) {
                    int16_t *dst = st->pending + (size_t)st->pending_frames * (size_t)ch_out;
                    for (int c = 0; c < ch_out; c++) {
                        dst[c] = float_to_i16(fout[(size_t)i * (size_t)ch_out + (size_t)c]);
                    }
                    st->pending_frames++;
                    st->total_frames++;
                }
            }
            if (sd.input_frames_used <= 0 && sd.output_frames_gen <= 0) {
                break;
            }
            used_total += sd.input_frames_used;
        }
        free(fout);
        free(fin);
        return 0;
    }

    if (wav_acm_pending_reserve(st, frames) != 0) {
        return -1;
    }
    for (uint32_t f = 0; f < frames; f++) {
        int16_t *dst = st->pending + (size_t)(st->pending_frames + f) * (size_t)ch_out;
        if (ch_out == 1) {
            float s;
            if (ch_in == 1) {
                s = in[f];
            }
            else {
                s = 0.5f * (in[(size_t)f * 2] + in[(size_t)f * 2 + 1]);
            }
            dst[0] = float_to_i16(s);
        }
        else {
            for (int c = 0; c < ch_out; c++) {
                float s = (c < ch_in) ? in[(size_t)f * (size_t)ch_in + (size_t)c] : 0.0f;
                dst[c] = float_to_i16(s);
            }
        }
    }
    st->pending_frames += frames;
    st->total_frames += frames;
    return 0;
}

static size_t wav_acm_drain_blocks(wav_acm_t *st, uint8_t *out, size_t out_cap)
{
    size_t written = 0;
    uint32_t fpb = (uint32_t)(st->frames_per_block > 0 ? st->frames_per_block : 1);
    size_t block_in_samples = (size_t)st->channels;

    if (fpb <= 1) {
        /* G.711: convert the whole pending batch in one ACM call. */
        while (st->pending_frames > 0) {
            if (out_cap <= written + 256) {
                break;
            }
            size_t room = out_cap - written - 256;
            uint32_t frames = st->pending_frames;
            size_t max_frames = room / (size_t)st->channels;
            if (max_frames < 1) {
                break;
            }
            if ((size_t)frames > max_frames) {
                frames = (uint32_t)max_frames;
            }
            if (frames > 4096) {
                frames = 4096;
            }
            size_t n = wav_acm_convert_block(st, st->pending, (int)frames,
                                             out + written, (int)(out_cap - written));
            if (n == 0) {
                break;
            }
            written += n;
            st->data_bytes += n;
            uint32_t remaining = st->pending_frames - frames;
            if (remaining > 0) {
                memmove(st->pending, st->pending + (size_t)frames * block_in_samples,
                        (size_t)remaining * block_in_samples * sizeof(int16_t));
            }
            st->pending_frames = remaining;
        }
        return written;
    }

    while (st->pending_frames >= fpb) {
        size_t need = (size_t)st->max_block_bytes + 64;
        if (out_cap - written < need) {
            break;
        }
        size_t n = wav_acm_convert_block(st, st->pending, (int)fpb,
                                         out + written, (int)(out_cap - written));
        if (n == 0) {
            break;
        }
        written += n;
        st->data_bytes += n;
        uint32_t remaining = st->pending_frames - fpb;
        if (remaining > 0) {
            memmove(st->pending, st->pending + (size_t)fpb * block_in_samples,
                    (size_t)remaining * block_in_samples * sizeof(int16_t));
        }
        st->pending_frames = remaining;
    }
    return written;
}

size_t wav_acm_encode_frames(wav_acm_t *st, const float *in, uint32_t frames,
                             uint8_t *out, size_t out_cap)
{
    if (st == NULL || in == NULL || out == NULL || st->pending == NULL) {
        return 0;
    }
    if (wav_acm_pcm_to_pending(st, in, frames) != 0) {
        return 0;
    }
    return wav_acm_drain_blocks(st, out, out_cap);
}

size_t wav_acm_flush(wav_acm_t *st, uint8_t *out, size_t out_cap)
{
    uint32_t fpb = (uint32_t)(st->frames_per_block > 0 ? st->frames_per_block : 1);
    size_t written = 0;

    if (st == NULL || out == NULL || st->pending == NULL) {
        return 0;
    }
    if (st->pending_frames == 0) {
        return 0;
    }
    if (fpb > 1) {
        uint32_t real = st->pending_frames;
        while (st->pending_frames < fpb) {
            memset(st->pending + (size_t)st->pending_frames * (size_t)st->channels,
                   0, (size_t)st->channels * sizeof(int16_t));
            st->pending_frames++;
        }
        size_t n = wav_acm_convert_block(st, st->pending, (int)fpb, out, (int)out_cap);
        if (n > 0) {
            written = n;
            st->data_bytes += n;
        }
        (void)real;
        st->pending_frames = 0;
    }
    return written;
}

int wav_acm_build_stream_header(uint8_t *out, int out_cap, wav_acm_t *st)
{
    uint8_t extra[128];
    int extra_len = 0;

    if (st == NULL || st->fmt_len < 16) {
        return -1;
    }
    /* st->fmt contains WAVEFORMATEX (16 bytes without cbSize, else 18 + extra). */
    if (st->cb_size > 0) {
        extra_len = (int)st->cb_size;
        memcpy(extra, st->fmt + 18, (size_t)extra_len);
    }
    size_t n = wav_build_header_generic(out, (size_t)out_cap, st->format_tag,
                                        st->channels, st->samplerate,
                                        st->avg_bytes_per_sec, st->block_align,
                                        st->bits_per_sample, extra, extra_len,
                                        1, 0, 0, 1);
    return n > 0 ? (int)n : -1;
}

int wav_acm_write_header(FILE *fd, wav_acm_t *st, int streaming)
{
    uint8_t hdr[256];
    uint8_t extra[128];
    int extra_len = 0;
    size_t n;

    if (fd == NULL || st == NULL || st->fmt_len < 16) {
        return -1;
    }
    if (st->cb_size > 0) {
        extra_len = (int)st->cb_size;
        memcpy(extra, st->fmt + 18, (size_t)extra_len);
    }
    n = wav_build_header_generic(hdr, sizeof(hdr), st->format_tag, st->channels,
                                 st->samplerate, st->avg_bytes_per_sec, st->block_align,
                                 st->bits_per_sample, extra, extra_len,
                                 streaming, st->total_frames, st->data_bytes, 1);
    if (n == 0) {
        return -1;
    }
    return wav_write_header_buf(fd, hdr, n);
}

void wav_acm_reset_file(wav_acm_t *st)
{
    if (st == NULL) {
        return;
    }
    wav_acm_close_stream(st);
    if (wav_acm_open_stream(st) != 0) {
        /* Leave has NULL; subsequent encodes will return 0 safely. */
    }
    if (st->rs_state != NULL) {
        src_reset((SRC_STATE *)st->rs_state);
    }
    st->pending_frames = 0;
    st->total_frames = 0;
    st->data_bytes = 0;
}

#else /* !_WIN32 */

int wav_acm_init(wav_acm_t *st, int codec, int channels, int samplerate)
{
    (void)st; (void)codec; (void)channels; (void)samplerate;
    return -1;
}
void wav_acm_free(wav_acm_t *st) { (void)st; }
size_t wav_acm_encode_frames(wav_acm_t *st, const float *in, uint32_t frames,
                             uint8_t *out, size_t out_cap)
{
    (void)st; (void)in; (void)frames; (void)out; (void)out_cap;
    return 0;
}
size_t wav_acm_flush(wav_acm_t *st, uint8_t *out, size_t out_cap)
{
    (void)st; (void)out; (void)out_cap;
    return 0;
}
int wav_acm_build_stream_header(uint8_t *out, int out_cap, wav_acm_t *st)
{
    (void)out; (void)out_cap; (void)st;
    return -1;
}
int wav_acm_write_header(FILE *fd, wav_acm_t *st, int streaming)
{
    (void)fd; (void)st; (void)streaming;
    return -1;
}
void wav_acm_reset_file(wav_acm_t *st) { (void)st; }

#endif /* _WIN32 */


int wav_mp3_write_header(FILE *fd, int channels, int samplerate, int bitrate_kbps,
                         int is_vbr, int frame_size, uint32_t sample_frames)
{
    unsigned char hdr[WAV_MP3_HEADER_SIZE];
    long end;
    long new_pos;
    uint32_t data_bytes;
    uint32_t byte_rate;

    if (fd == NULL || channels < 1 || samplerate <= 0) {
        return -1;
    }
    end = ftell(fd);
    if (end < 0 || end < WAV_MP3_HEADER_SIZE) {
        if (fseek(fd, 0, SEEK_END) != 0) {
            return -1;
        }
        end = ftell(fd);
        if (end < 0) {
            return -1;
        }
    }
    data_bytes = (end > WAV_MP3_HEADER_SIZE) ? (uint32_t)(end - WAV_MP3_HEADER_SIZE) : 0;
    if (frame_size <= 0) {
        frame_size = 417;
    }
    byte_rate = (bitrate_kbps > 0) ? (uint32_t)(((uint64_t)bitrate_kbps * 1000ULL) / 8ULL)
                                   : (uint32_t)(((uint64_t)frame_size * (uint64_t)samplerate) / 1152ULL);

    memset(hdr, 0, sizeof(hdr));
    memcpy(hdr + 0, "RIFF", 4);
    put_u32(hdr + 4, (uint32_t)(WAV_MP3_HEADER_SIZE - 8) + data_bytes);
    memcpy(hdr + 8, "WAVE", 4);
    memcpy(hdr + 12, "fmt ", 4);
    put_u32(hdr + 16, 30);
    put_u16(hdr + 20, 0x0055);             /* WAVE_FORMAT_MPEGLAYER3 */
    put_u16(hdr + 22, (uint16_t)channels);
    put_u32(hdr + 24, (uint32_t)samplerate);
    put_u32(hdr + 28, byte_rate);
    put_u16(hdr + 32, (uint16_t)frame_size); /* nBlockAlign */
    put_u16(hdr + 34, 0);                  /* wBitsPerSample */
    put_u16(hdr + 36, 12);                 /* cbSize */
    put_u16(hdr + 38, 1);                  /* wID = MPEGLAYER3_ID_MPEG */
    put_u32(hdr + 40, is_vbr ? 0u : 2u);   /* fdwFlags: padding off for CBR */
    put_u16(hdr + 44, (uint16_t)frame_size); /* nBlockSize */
    put_u16(hdr + 46, 1);                  /* nFramesPerBlock */
    put_u16(hdr + 48, 576);                /* nCodecDelay */
    memcpy(hdr + 50, "fact", 4);
    put_u32(hdr + 54, 4);
    put_u32(hdr + 58, sample_frames);
    memcpy(hdr + 62, "data", 4);
    put_u32(hdr + 66, data_bytes);

    if (fseek(fd, 0, SEEK_SET) != 0) {
        return -1;
    }
    if (fwrite(hdr, 1, sizeof(hdr), fd) != sizeof(hdr)) {
        return -1;
    }
    fflush(fd);
    new_pos = (end < (long)WAV_MP3_HEADER_SIZE) ? (long)WAV_MP3_HEADER_SIZE : end;
    if (fseek(fd, new_pos, SEEK_SET) != 0) {
        return -1;
    }
    return 0;
}
