# BUTT xHE/HLS Mod

## Project overview, license and features

BUTT 1.47.0 – modification “xHE/HLS Mod” for xHE-AAC (USAC), HLS/DASH and
extended codec/container selection. Based on BUTT 1.47.0 by Daniel Noethen
(GPL-2.0-or-later). The changes are released under **GPL-2.0-or-later** as
well; full source code in `src\`, binary `bin\butt.exe` (1,388,795 bytes,
SHA256 `D68BB54DAA222F52F2CC8B899CF4A22ABF3E56C76851B7B6C8E6D5136074F4AA`).
Copyright and license texts: `COPYING`, `bin\butt.COPYING`; third-party
components: `THIRD-PARTY.md`.

**Important:** the Fraunhofer FDK runtime (`libfdk-aac-2.dll`,
`libfdk-xhe-aac-0.dll`) is **not** included (separate license, no
redistribution permitted). See Installation for how to obtain it; without
it, AAC/xHE-AAC profiles are unavailable while the other codecs remain usable.

### Relationship to the other projects

The release consists of three projects: **BUTT xHE/HLS Mod**, **Icecast xHE/HLS Mod** and **xHE/HLS Plugin for Streaming**.

- **Icecast xHE/HLS Mod** is the matching
  streaming server: BUTT sends one classic source stream per mount to
  Icecast, which derives HLS/DASH from it and serves the status page with the
  web player. The production profiles `config\buttrc_024k_xhe.cfg` (xHE-AAC
  24 kbps, mount `stream024`) and `config\buttrc_128k_opus.cfg` (Opus
  128 kbps, mount `stream128`) match
  `config\icecast.srv.xml` in **Icecast xHE/HLS Mod** (port 6640); the demo
  profiles `config\buttrc` and `config\buttrc2` match
  `config\icecast.xml` in **Icecast xHE/HLS Mod** (port 8000).
- **xHE/HLS Plugin for Streaming** is an optional
  client for the resulting streams (direct, HLS, DASH, playlists); it is not
  required by BUTT.
- Keep the source password in sync between the BUTT profiles and the Icecast
  configuration (placeholder `change-me-source` in the release copies).

### Features

- **Codecs:** AAC (profiles Auto, AAC-LC, HE-AAC v1, HE-AAC v2, xHE-AAC),
  Opus, Vorbis, MP3 (LAME), FLAC, WAV; AAC bitrates 8–2048 kbps (28 presets
  + `Custom…`), VBR levels 0–6 (xHE) and 1–5 (legacy).
- **Streaming protocols per codec:** classic stream (`/mount`), HLS
  (`/mount/hls.m3u8`) and DASH (`/mount/manifest.mpd`), selectable
  individually; the classic stream remains independent of the HLS/DASH
  container.
- **Streaming containers:** AAC xHE always fMP4; legacy AAC classic
  ADTS/LOAS or fMP4, HLS/DASH fMP4. Opus classic Ogg/fMP4/WebM, HLS/DASH
  fMP4/WebM. Vorbis classic Ogg/WebM, HLS/DASH WebM. FLAC classic Ogg
  FLAC/fMP4, HLS/DASH fMP4. MP3 classic ES/fMP4, HLS/DASH ES (packed audio,
  default) or fMP4. WAV experimental (classic only).
- **Recording:** MP3 (ES `.mp3`, MP3-in-WAV `.wav`), AAC (raw ADTS/LOAS
  `.aac`/`.loas`, fMP4 `.m4a`), Opus (Ogg/fMP4/WebM), Vorbis (Ogg/WebM),
  FLAC (`.flac`), WAV (PCM 4–32 bit/f32 as well as IMA-ADPCM, MS-ADPCM,
  A-law, µ-law, GSM); recording scheduler (start/stop, split, sync to full
  hour).
- **Audio/DSP:** PortAudio devices, three built-in virtual generators
  (`Internal Test Signal`, `Internal Ambient` – Ambiente 9.0 reference
  synthesis, see revision history, `Internal Spectrum`), WASAPI loopback
  inputs, resampler per direction, EQ, low-pass, compressor,
  mixer with cross-fader, VU meters.
- **Operation:** portable configuration (`-c`), control server (TCP/UDP,
  local-only by default), reconnect, song update, log/crash logger, lock
  against settings changes while streaming/recording; fMP4 init
  (`ftyp`+`moov`) is resent on every AAC/xHE stream start/reconnect.

## Installation and prerequisites

- Windows 10/11 x64; place the extracted folder anywhere (relative paths).
- **FDK-AAC 3.0.0 (not included):** extract the MSYS2 package
  `mingw-w64-ucrt-x86_64-fdk-aac` 3.0.0-1
  (`https://repo.msys2.org/mingw/ucrt64/mingw-w64-ucrt-x86_64-fdk-aac-3.0.0-1-any.pkg.tar.zst`)
  and copy `libfdk-aac-2.dll` and `libfdk-xhe-aac-0.dll` from `ucrt64\bin\`
  into `bin\` next to `butt.exe`.
  Source: `https://github.com/mstorsjo/fdk-aac` (tag `v3.0.0`,
  `fdk-aac-3.0.0.tar.gz`); license: Fraunhofer FDK AAC (proprietary, no
  patent grant) – see `THIRD-PARTY.md`.
- All other runtime DLLs are included in `bin\`; their license texts are
  placed flat next to them (`bin\*.COPYING`, `bin\*.LICENSE*`,
  `bin\gettext-runtime.*`, `bin\portaudio.*`, etc.).
- **Start (demo, Icecast on port 8000):** `bin\start_butt.cmd` (profile
  `config\buttrc`, control port 1256) or `bin\start_butt2.cmd`
  (`config\buttrc2`, control port 1257); matching Icecast test
  configuration: `start_icecast.cmd` in **Icecast xHE/HLS Mod**.
- **Start (production profiles, Icecast on port 6640):**
  `bin\start_butt_024k.cmd` (xHE-AAC 24 kbps, mount `stream024`) or
  `bin\start_butt_128k.cmd` (Opus 128 kbps VBR, mount `stream128`). Both use
  `config\buttrc_024k_xhe.cfg` / `config\buttrc_128k_opus.cfg` with the
  placeholder password `change-me-source` – set it before use in BUTT **and**
  in the Icecast configuration (`config\icecast.srv.xml` in **Icecast xHE/HLS Mod**).
  The start scripts of each project are launched separately.
- GUI start without a configuration switch: `bin\butt.exe`; without `-c`,
  BUTT looks for `buttrc` next to `butt.exe` first, otherwise
  `%APPDATA%\BUTT-xHE-HLS-Mod\buttrc` (portable mode preferred).
- **Build from source (optional, MSYS2 UCRT64):** dependencies `fltk` 1.4
  (`fltk-config`), `libogg`, `libvorbis`, `libvorbisenc`, `opus`,
  `libmp3lame`, `flac`, `portaudio`, `portmidi`, `libsamplerate`, `libcurl`,
  `openssl`, `libdatachannel`, `gettext`/`libintl`; `gcc`/`g++`, `make`.
  In `src\`:
  `./configure --prefix=<prefix> [CPPFLAGS=-I<prefix>/include LDFLAGS=-L<prefix>/lib]`
  and `make -j8` (in-tree) → `src\src\butt.exe`; on Windows `configure.ac`
  links `-lmsacm32 -lksuser`. `src\` is the complete, self-contained BUTT
  source tree (Autotools; sources in `src\src\`, `FLTK` in `src\src\FLTK\`).

## Program help

```
Usage: butt [-h | -v | -s [name] | -u <song name> | -M <streaming signal threshold> | -m <streaming silence threshold> | -O <recording signal threshold> | -o <recording silence threshold> | -SLdrtqn | -c <config_path>] [-A | -U | -x] [-a <addr>] [-p <port>]
```

| Option | Meaning |
|---|---|
| `-h`, `-v` | help / version information |
| `-c <path>` | configuration file |
| `-L` | list available audio devices |
| `-A` / `-U` / `-x` | control server reachable from the network / UDP instead of TCP / disabled |
| `-a <addr>`, `-p <port>` | control address (default `127.0.0.1`) and port (default `1256`) |
| `-s [name]`, `-d` | connect stream (`-s` with server name from the configuration) / disconnect |
| `-r`, `-t`, `-n` | start / stop / split recording |
| `-q`, `-u <title>`, `-S` | quit / update song title / query status |
| `-M`, `-m`, `-O`, `-o <s>` | signal/silence thresholds for streaming or recording |

Control commands act on a running instance listening on the matching control
port (one command per invocation); exit codes: `0` = success, `1` = error
(option/port/connection/configuration), `0xC0000135` = missing DLL (Windows
loader). Examples: `butt.exe -L`, `butt.exe -c config\buttrc -p 1256`,
`butt.exe -S -p 1256`, `butt.exe -u "My title" -p 1256`.

## Configuration help

The configuration is an INI file (UTF-8, LF). Sample files in
`bin\config\`: `buttrc`, `buttrc2`, `buttrc_rec_m4a` (demo, port 8000) and
`buttrc_024k_xhe.cfg`, `buttrc_128k_opus.cfg` (production profiles, port
6640).

| Section | Contents (selection) |
|---|---|
| `[main]` | `server`, `srv_ent` (name of the server section), `num_of_srv`, `connect_at_startup`, `reconnect_delay`, `gain`, `song_*`, update switches (`app_update_service`, `app_update`, `check_for_update`) |
| `[audio]` | `device`, `device2`, `samplerate`, `bitrate`, `channel`, `codec` (`aac`, `opus`, `vorbis`, `mp3`, `flac`, `wav`), resampler (`resampler_active`, `resampler_freq`, `resampler_active_rec`, …) |
| `[record]` | `codec`, `bitrate`, `folder`, `filename`, `start_rec`, `stop_rec`, `rec_after_launch`, `split_time`, `sync_to_hour`, `overwrite_files`, `mp4_container` |
| `[aac_codec_stream]` | `profile` (0 Auto, 1 LC, 2 HE v1, 3 HE v2, 4 xHE), `bitrate_mode`, `vbr_level`, `afterburner`, `classic_fmp4`, `proto_classic`, `proto_hls`, `proto_dash` |
| `[opus_codec_stream]` | `bitrate_mode`, `quality`, `audio_type`, `bandwidth`, `classic_container` (0 Ogg, 1 fMP4, 2 WebM), `container` (HLS/DASH: 0 fMP4, 1 WebM), `proto_*` |
| `[vorbis_codec_stream]` | `bitrate_mode`, `vbr_quality_f`, `classic_webm`, `proto_*` |
| `[flac_codec_stream]` | `bit_depth`, `compression`, `classic_fmp4`, `proto_*` |
| `[mp3_codec_stream]` | `enc_quality`, `bitrate_mode`, `classic_fmp4`, `hls_fmp4`, `proto_*` |
| `[wav_codec_stream]` | `bit_depth`, `float32`, `codec`, `pcm_endianness`, `enable_experimental_streaming`, `enable_extra_codecs`, `proto_*` |
| `[mp3_codec_rec]`, `[aac_codec_rec]`, `[opus_codec_rec]`, `[vorbis_codec_rec]`, `[flac_codec_rec]`, `[wav_codec_rec]` | codec-specific recording options (`container`, `bitrate`, `quality`, `vbr_level`, `adpcm`, …) |
| `[dsp]` | `equalizer`, `eq_preset`, `gain1`…, `lowpass_active`, `lowpass_freq`, `compressor`, `threshold`, `ratio`, `attack`, `release`, `makeup_gain` |
| `[mixer]` | input gain/mute, `cross_fader` |
| `[gui]` | window position/height, `lang_str`, `crash_logger`, `show_listeners`, `vu_*_color`, extended options (`option01`–`option05`) |
| `[<server name>]` | `address`, `port`, `usr`, `password`, `mount` (without leading `/`), `type` (1 = Icecast), `tls`, `protocol`, `cert_hash`, `custom_listener_url`, `custom_listener_mount` |

`proto_classic`, `proto_hls`, `proto_dash` (`0`/`1`) enable the protocols per
codec; classic and HLS/DASH containers are coupled accordingly (e.g. Opus
classic fMP4/WebM forces the same HLS/DASH container). The server section
name must match the `server` value in `[main]`. Settings are locked while a
stream or recording is active.

## Technical and design decisions

- **License separation:** BUTT and its modifications form a GPL-2.0-or-later
  work; the binary is shipped together with the complete source code in
  `src\`. FDK-AAC is a separate, dynamically loaded runtime component (no
  link dependency); it is referenced in `README.md` and `THIRD-PARTY.md`
  only.
- **One source stream per mount:** BUTT sends exactly one classic stream per
  mount (AAC fMP4/ADTS, Ogg, WebM, MP3 ES/fMP4, WAV); HLS/DASH are derived by
  the remuxer of **Icecast xHE/HLS Mod**. This keeps classic playback
  independent of the HLS/DASH container choice.
- **fMP4 init fix:** BUTT resends `ftyp`+`moov` on every AAC/xHE stream start
  and reconnect so Icecast can reinitialize its fMP4 remuxer
  (`aac_enc_stream_begin()` in `aac_encode.cpp`/`fl_callbacks.cpp`).
- **Portable builds:** `src\` is a complete Autotools tree without temp or
  project-specific paths; on Windows `configure.ac` additionally links
  `-lmsacm32 -lksuser` (WAV/ACM muxer, kernel-streaming formats).
- **Known limits:** AAC/xHE require the FDK DLLs; xHE is not decodable by
  every browser/player (the web player of **Icecast xHE/HLS Mod** uses native
  playback or MSE, otherwise offers a direct link). WAV streaming options are
  marked experimental. The test build was produced on Windows x64 with MSYS2
  UCRT64.


## Revision history

### Revision 2026-12-29

- WebRTC optional, Bluetooth device listing fix.
- Log panel: `Recording to:` and the startup config/recording-folder paths
  are printed as single clickable blue-underlined lines (backslash-normalized
  on Windows); clicking such a line opens the containing folder in the file
  manager (`Fl_Info_Text_Display`, `fl_info_display.h`).
- Three built-in virtual generators (treated like microphone inputs,
  selectable per config): `Internal Test Signal` (engineering signal:
  constant tones or duplicate-detection pattern with log sweep, burst
  waves and gate cycles), `Internal Ambient` (Ambiente 9.0 reference
  synthesis - one 42 s cycle with 10 chord blocks [boundary chain
  3900-23800 Hz], 20-note melody, rank ladder + window groups, 3-band
  warble ramp 1-15.3 kHz, pink-noise carpet; the right channel is the
  time-mirrored cycle buffer; the asymmetric junction silence [cycle
  end 4/3 s + cycle start 2/3 s, both exact digital zero] makes the
  silence travel L -> both -> R at every cycle boundary; verified
  tonally bit-exact against the reference WAV), `Internal Spectrum`
  (pink bed + logarithmic sweep 40 Hz-16 kHz + pad).
- Test matrix: 22 mounts on port 6642 at 8-320 kbps (mp3, opus, vorbis
  and the AAC profiles LC, HE-AACv1, HE-AACv2, xHE-AAC; plus a FLAC
  reference mount and `/t-sig` carrying the full-spectrum signal).
- Configuration notes: all `buttrc_*` files are LF-only (the config
  parser hangs on CRLF); every instance records with its stream
  settings, AAC recordings as fMP4 (`.m4a`).