// Minimal live WebM (Matroska/EBML) muxer for Vorbis
//
// This program is free software; you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation; either version 2, or (at your option)
// any later version.
//
// The muxer writes one EBML header + Segment (unknown size) + Info + Tracks
// (the WebM initialisation part used by DASH/WebM) followed by Clusters with
// unknown size.  A new Cluster is started every two seconds; Icecast uses the
// Cluster boundaries as DASH segments.

#ifndef WEBM_MUX_H
#define WEBM_MUX_H

#include <stdint.h>
#include <stdio.h>

struct webm_mux;

/* Builds the WebM header from the three Vorbis header packets. */
struct webm_mux *webm_mux_create(int samplerate, int channels,
                                 const unsigned char *ident, int ident_len,
                                 const unsigned char *comment, int comment_len,
                                 const unsigned char *setup, int setup_len);

/* Opus in WebM: codec private is the 19+ byte OpusHead packet. */
struct webm_mux *webm_mux_create_opus(int samplerate, int channels,
                                      const unsigned char *opus_head, int opus_head_len);
/* FLAC in Matroska/WebM: codec private is the 34 byte STREAMINFO block. */
struct webm_mux *webm_mux_create_flac(int samplerate, int channels,
                                      const unsigned char *streaminfo, int streaminfo_len);
/* Generic Matroska/WebM audio track (is_webm: 1=webm, 0=matroska .mka). */
struct webm_mux *webm_mux_create_generic_ex(int samplerate, int channels,
                                            const char *codec_id,
                                            const unsigned char *priv_data, int priv_len,
                                            int is_webm,
                                            uint64_t codec_delay_ns,
                                            uint64_t seek_preroll_ns,
                                            uint32_t default_duration_ns,
                                            int bit_depth);
struct webm_mux *webm_mux_create_vorbis_ex(int samplerate, int channels,
                                           const unsigned char *ident, int ident_len,
                                           const unsigned char *comment, int comment_len,
                                           const unsigned char *setup, int setup_len,
                                           int is_webm);
struct webm_mux *webm_mux_create_opus_ex(int samplerate, int channels,
                                         const unsigned char *opus_head, int opus_head_len,
                                         int is_webm);
struct webm_mux *webm_mux_create_flac_ex(int samplerate, int channels,
                                         const unsigned char *priv, int priv_len,
                                         int bit_depth, int is_webm);
/* Patch the Info/Duration field of the written file with last_tc milliseconds. */
int webm_mux_write_duration(FILE *fd, struct webm_mux *m);
int64_t webm_mux_get_last_tc_ms(struct webm_mux *m);
void webm_mux_free(struct webm_mux *m);

/* Appends one Vorbis audio packet.  granulepos is the packet granule
 * position from libvorbis (end sample position; < 0 means unknown). */
int webm_mux_add_packet(struct webm_mux *m, const unsigned char *data, int len,
                        int64_t granulepos);

/* Copies up to max_len pending bytes. */
int webm_mux_drain(struct webm_mux *m, char *out, int max_len);

#endif
