// wav_mux.h - live WAV (PCM/float) muxer and IMA-ADPCM block encoder for butt
//
// Experimental uncompressed WAV streaming plus IMA-ADPCM WAV recording.
// Only IMA-ADPCM (WAVE format tag 0x0011) is implemented, never Microsoft
// ADPCM (tag 0x0002).

#ifndef WAV_MUX_H
#define WAV_MUX_H

#include <stdio.h>
#include <stdint.h>
#include <stddef.h>

#define WAV_IMA_BLOCK_ALIGN_PER_CHANNEL 256
#define WAV_IMA_SAMPLES_PER_BLOCK       505
#define WAV_IMA_MAX_CHANNELS            2
#define WAV_IMA_HEADER_SIZE             60

/* WAV payload codec identifiers (persisted in cfg.wav_codec_stream.codec and
 * cfg.wav_codec_rec.codec).  PCM/float keeps using bit_depth + float32. */
#define WAV_CODEC_PCM        0
#define WAV_CODEC_IMA_ADPCM  1
#define WAV_CODEC_MS_ADPCM   2
#define WAV_CODEC_ALAW       3
#define WAV_CODEC_ULAW       4
#define WAV_CODEC_GSM610     5

/* Build a streaming WAV header (RIFF/fmt /data) with unknown RIFF and data
 * sizes (0xFFFFFFFF) so browsers/players treat the stream as open ended.
 * bit_depth: 8 (unsigned), 16, 24, 32 (signed PCM) or 32 with float32=1
 * (IEEE float, format tag 3). Returns header length (44) or -1. */
int wav_mux_build_stream_header(uint8_t *out, int out_size, short channels,
                                int samplerate, short bit_depth, int float32);

/* Convert interleaved float samples (-1.0..1.0) to WAV sample bytes.
 * samples is the total number of float samples (frames * channels).
 * out must have room for samples * (float32 ? 4 : bit_depth/8) bytes.
 * Returns the number of bytes written. */
size_t wav_mux_convert_samples(const float *in, uint32_t samples,
                               short bit_depth, int float32, uint8_t *out);

/* ---- IMA-ADPCM (IMA only, format tag 0x0011) --------------------------- */

typedef struct {
    int channels;
    int samplerate;
    int block_align;
    int samples_per_block;

    /* Interleaved pending PCM frames (int16 per sample). */
    int16_t *pending;
    uint32_t pending_frames;
    int16_t last[WAV_IMA_MAX_CHANNELS];

    /* Statistics for the RIFF/fact/data header. */
    uint32_t total_frames;   /* real (unpadded) frames written */
    uint64_t blocks_written; /* complete 256*channels byte blocks */
} wav_ima_t;

void wav_ima_init(wav_ima_t *st, int channels, int samplerate);
void wav_ima_free(wav_ima_t *st);

/* Rewrite the 60 byte IMA-ADPCM WAV header at the beginning of fd and seek
 * back to the end of file. Returns 0 on success. */
int wav_ima_write_header(FILE *fd, wav_ima_t *st);

/* Encode float frames into complete IMA-ADPCM blocks. out must have room for
 * at least ((frames + pending_frames) / samples_per_block) * block_align
 * bytes. Returns the number of bytes written to out (0 if no block is full). */
size_t wav_ima_encode_frames(wav_ima_t *st, const float *in, uint32_t frames,
                             uint8_t *out, size_t out_cap);

/* Flush a partial pending block padded with the last sample (so players do
 * not click at the end). The real frame count in total_frames is unchanged.
 * Returns block_align bytes or 0 if there was nothing pending. */
size_t wav_ima_flush(wav_ima_t *st, uint8_t *out, size_t out_cap);

/* Reset statistics/pending data for a new output file (same stream). */
void wav_ima_reset_file(wav_ima_t *st);

/* Build a streaming IMA-ADPCM WAV header with unknown RIFF/data/fact sizes
 * (fmt 20 + fact + data). Returns 60 on success. */
int wav_ima_build_stream_header(uint8_t *out, int out_size, int channels, int samplerate);

/* ---- Microsoft ACM backed codecs: MS-ADPCM, A-law, u-law, GSM 6.10 ----- */

typedef struct {
    int codec;             /* WAV_CODEC_MS_ADPCM / ALAW / ULAW / GSM610 */
    int src_channels;      /* input channels (1 or 2) */
    int channels;          /* channels stored in the WAV header */
    int in_samplerate;     /* input sample rate before any codec fallback */
    int samplerate;        /* sample rate stored in the WAV header */
    int block_align;
    int bits_per_sample;
    int avg_bytes_per_sec;
    int frames_per_block;  /* input frames per codec block (1 for G.711) */
    int max_block_bytes;   /* maximum output bytes per converted block */
    uint16_t format_tag;
    uint16_t cb_size;
    unsigned char fmt[128]; /* complete fmt chunk payload */
    int fmt_len;

    void *has;             /* HACMSTREAM */
    void *src_fmt;         /* WAVEFORMATEX* */
    void *dst_fmt;         /* WAVEFORMATEX* */
    void *rs_state;        /* SRC_STATE* when the codec forced a lower rate */

    int16_t *pending;      /* interleaved int16 frames for the output channels */
    uint32_t pending_frames;
    uint32_t pending_cap;

    uint32_t total_frames;
    uint64_t data_bytes;
} wav_acm_t;

/* Initialize an ACM encoder for the given WAV codec.  GSM 6.10 is mono only;
 * stereo input is downmixed to mono.  Returns 0 on success. */
int wav_acm_init(wav_acm_t *st, int codec, int channels, int samplerate);
void wav_acm_free(wav_acm_t *st);

/* Rewrite the WAV header at the start of fd.  For streaming=1 all sizes and
 * the fact sample count stay unknown (0xFFFFFFFF / 0); for streaming=0 the
 * real data size and frame count are written. */
int wav_acm_write_header(FILE *fd, wav_acm_t *st, int streaming);
int wav_acm_build_stream_header(uint8_t *out, int out_cap, wav_acm_t *st);

/* Encode float frames into complete codec blocks.  Returns bytes written. */
size_t wav_acm_encode_frames(wav_acm_t *st, const float *in, uint32_t frames,
                             uint8_t *out, size_t out_cap);

/* Flush a partial block padded with silence. */
size_t wav_acm_flush(wav_acm_t *st, uint8_t *out, size_t out_cap);

/* Reset file statistics and codec state for a new output file. */
void wav_acm_reset_file(wav_acm_t *st);

/* ---- MP3 in RIFF WAV (MPEG Audio, format tag 0x0055) ------------------ */
#define WAV_MP3_HEADER_SIZE 70

/* Rewrites a 70 byte RIFF/WAVE header with MPEGLAYER3 fmt chunk, fact chunk
 * and current data size, then restores the file position to the end.
 * bitrate_kbps is the nominal/average MPEG bitrate; frame_size is the MPEG
 * frame size in bytes; sample_frames is the decoded sample count per channel
 * (fact chunk). */
int wav_mp3_write_header(FILE *fd, int channels, int samplerate, int bitrate_kbps,
                         int is_vbr, int frame_size, uint32_t sample_frames);

#endif /* WAV_MUX_H */
