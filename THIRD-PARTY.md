# THIRD-PARTY – BUTT xHE/HLS Mod

General notice on the third-party components of this project. The complete
license texts are included unchanged, flat, next to the binaries in `bin\`;
the mapping is shown in the “License text in `bin\`” column.

| Component | Version | License | Location / license text in `bin\` |
|---|---|---|---|
| BUTT (base) | 1.47.0 | GPL-2.0-or-later | `src\` (original tree), `COPYING`, `bin\butt.COPYING` |
| BUTT xHE/HLS Mod (changes) | 2026-12-26 | GPL-2.0-or-later | `src\`, `bin\butt.exe` |
| brotli (`libbrotlicommon.dll`, `libbrotlidec.dll`) | 1.2.1-2 | MIT | `brotli.LICENSE` |
| OpenSSL (`libcrypto-4-x64.dll`, `libssl-4-x64.dll`) | 4.1.1-2 | Apache-2.0 | `openssl.LICENSE` |
| curl (`libcurl-4.dll`) | 8.24.0-1 | curl (MIT/X-style) | `curl.COPYING` |
| FLAC (`libFLAC.dll`) | 1.5.0-3 | BSD-3-Clause (Xiph) / GPL-2.0 | `flac.COPYING.Xiph`, `flac.COPYING.GPL` |
| FLTK (`libfltk-1.4.dll`, `libfltk_images-1.4.dll`) | 1.4.5-1 | LGPL-2.0 with FLTK exception | `fltk.COPYING` |
| GCC runtime (`libgcc_s_seh-1.dll`) | 16.2.0-7 | GPL-3.0 with GCC Runtime Library Exception | `libgcc.COPYING3`, `libgcc.COPYING.RUNTIME` |
| libstdc++ (`libstdc++-6.dll`) | 16.2.0-7 | GPL-3.0 with GCC Runtime Library Exception | `libstdc++.COPYING3`, `libstdc++.COPYING.RUNTIME` |
| gettext-runtime (`libintl-8.dll`) | 1.0-1 | LGPL-2.1-or-later | `gettext-runtime.COPYING`, `gettext-runtime.intl.COPYING.LIB`, `gettext-runtime.libasprintf.*` |
| libiconv (`libiconv-2.dll`) | 1.19.1-1 | LGPL-2.1-or-later | `libiconv.COPYING`, `libiconv.COPYING.LIB`, `libiconv.libcharset.COPYING.LIB` |
| libidn2 (`libidn2-0.dll`) | 2.3.8-5 | LGPL-3.0-or-later | `libidn2.COPYING`, `libidn2.COPYING.LESSERv3` |
| libunistring (`libunistring-5.dll`) | 1.5-1 | LGPL-3.0-or-later / GPL-2.0-or-later | `libunistring.LICENSE`, `libunistring.LICENSE.LIB` |
| libjpeg-turbo (`libjpeg-8.dll`) | 3.2.1-1 | BSD-3-Clause / IJG | `libjpeg-turbo.LICENSE.md`, `libjpeg-turbo.README.ijg` |
| LAME (`libmp3lame-0.dll`) | 4.1-1 | LGPL-2.0 | `lame.COPYING` |
| mpg123 (`libmpg123-0.dll`) | 1.34.1-1 | LGPL-2.1-or-later | `mpg123.COPYING` |
| nghttp2 (`libnghttp2-14.dll`) | 1.71.0-1 | MIT | `nghttp2.COPYING` |
| nghttp3 (`libnghttp3-9.dll`) | 1.19.0-1 | MIT | `nghttp3.COPYING` |
| ngtcp2 (`libngtcp2-16.dll`, `libngtcp2_crypto_ossl-0.dll`) | 1.26.0-3 | MIT | `ngtcp2.COPYING` |
| libogg (`libogg-0.dll`) | 1.3.6-1 | BSD-3-Clause | `libogg.COPYING` |
| Opus (`libopus-0.dll`) | 1.6.1-2 | BSD-3-Clause | `opus.COPYING` |
| libpng (`libpng16-16.dll`) | 1.6.59-2 | libpng | `libpng.LICENSE` |
| PortAudio (`libportaudio.dll`) | 19.7.0-7 | MIT | `portaudio.LICENSE.txt`, `portaudio.README.md` |
| PortMidi (`libportmidi.dll`) | 2.0.8-1 | MIT | `portmidi.license.txt` |
| libpsl (`libpsl-5.dll`) | 0.23.3-1 | MIT | `libpsl.COPYING` |
| libsamplerate (`libsamplerate-0.dll`) | 0.2.2-1 | BSD-2-Clause | `libsamplerate.COPYING`, `libsamplerate.license.md` |
| libssh2 (`libssh2-1.dll`) | 1.11.1-4 | BSD-3-Clause | `libssh2.COPYING` |
| libvorbis (`libvorbis-0.dll`, `libvorbisenc-2.dll`) | 1.3.7-3 | BSD-3-Clause | `libvorbis.COPYING` |
| libwinpthread (`libwinpthread-1.dll`) | 14.0.0 | MIT | `libwinpthread.COPYING` |
| zlib (`libz-1.dll`, `zlib1.dll`) | 1.4-3 | zlib | `zlib.LICENSE` |
| zstd (`libzstd.dll`) | 1.6.0-1 | BSD-3-Clause / GPL-2.0 | `zstd.LICENSE` |
| libdatachannel (`msys-datachannel-0.25.dll`, includes libjuice, libsrtp, plog, usrsctp) | 0.25.0 | MPL-2.0 (libdatachannel/libjuice); MIT (plog); BSD-3-Clause (libsrtp/usrsctp) | `libdatachannel.LICENSE`, `libjuice.LICENSE`, `plog.LICENSE`, `libsrtp.LICENSE`, `usrsctp.LICENSE` |

## Not included: Fraunhofer FDK AAC (runtime dependency)

| Component | Version | License | Source / how to obtain |
|---|---|---|---|
| FDK-AAC incl. xHE-AAC encoder (`libfdk-aac-2.dll`, `libfdk-xhe-aac-0.dll`) | 3.0.0 (MSYS2 `fdk-aac` 3.0.0-1) | Fraunhofer FDK AAC License (proprietary, no patent grant) | MSYS2 UCRT64: `https://repo.msys2.org/mingw/ucrt64/mingw-w64-ucrt-x86_64-fdk-aac-3.0.0-1-any.pkg.tar.zst`; source: `https://github.com/mstorsjo/fdk-aac` (tag `v3.0.0`) |

The FDK DLLs are not part of this project and are not redistributed; they
are loaded at runtime from `bin\` and must be obtained by the user from the
MSYS2 package named above. The FDK license terms apply in addition to the
licenses listed here.
