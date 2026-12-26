// Generic fragmented MP4 (CMAF) live muxer for Opus and FLAC
//
// This program is free software; you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation; either version 2, or (at your option)
// any later version.
//
// The muxer produces one initialisation segment (ftyp + moov) followed by
// media fragments (moof + mdat).  Each fragment is cut after roughly one
// second, so Icecast can publish the fragments as HLS/DASH segments.

#ifndef FMP4_MUX_H
#define FMP4_MUX_H

#include <stdint.h>

#define FMP4_CODEC_OPUS 1
#define FMP4_CODEC_FLAC 2
#define FMP4_CODEC_MP3 3
#define FMP4_CODEC_PCM 4

struct fmp4_mux;

/* Creates a muxer and queues the initialisation segment.
 *   Opus: config is the 19+ byte OpusHead packet from opus_header_to_packet();
 *         samplerate is the Opus media timescale (48000) and frame_len = 960.
 *   FLAC: config is the 34 byte STREAMINFO block, frame_len may be 0. */
struct fmp4_mux *fmp4_mux_create(int codec, uint32_t samplerate, int channels,
                                 uint32_t frame_len, const unsigned char *config,
                                 int config_len);
/* MPEG Audio (MP3) track: mp4a sample entry with esds OTI 0x6B/0x69. */
struct fmp4_mux *fmp4_mux_create_mp3(uint32_t samplerate, int channels,
                                     uint32_t frame_len);
/* Uncompressed PCM track: ipcm (integer) or fpcm (float) sample entry with
 * pcmC (little-endian) and, for >1 channel, chnl (ISO/IEC 23003-5). */
struct fmp4_mux *fmp4_mux_create_pcm(uint32_t samplerate, int channels,
                                     uint32_t frame_len, int bit_depth,
                                     int float32);
void fmp4_mux_free(struct fmp4_mux *m);

/* Appends one access unit / frame. All supported audio frames are random
 * access points, sync != 0 marks the sample as sync sample. */
int fmp4_mux_add_frame(struct fmp4_mux *m, const unsigned char *data, int len,
                       uint32_t dur, int sync);

/* Flushes all buffered samples into a completed fragment. */
int fmp4_mux_flush(struct fmp4_mux *m);

/* Copies up to max_len pending bytes (init segment and finished fragments). */
int fmp4_mux_drain(struct fmp4_mux *m, char *out, int max_len);

#endif
