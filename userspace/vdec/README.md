# Hardware video decoding (Galaxy M02)

H.264 video plays through the phone's own decoder instead of the CPU.

| Part | What it does |
|---|---|
| `vdecd.c` | `tantraos-vdecd`, one process per video, started by systemd for each connection to `/run/tantraos-vdec.sock`. Loads MediaTek's OpenMAX component with libhybris and passes frames on in shared memory |
| `gsttantravdec.c` | The GStreamer element `tantravdec`, which every app that plays video gets by itself (it ranks above the software decoder) |
| `vdec-proto.h` | The messages between them |
| `firmware.sha256` | The libraries taken from the phone's stock firmware: MediaTek's and Android's own. `make m02-firmware` puts them into `dl/fw/m02-hybris`; they are not in git and must not be shared |
| `test-omxdec.c`, `test-mp4au.py` | The first test, without GStreamer |

Why a service: apps, web pages above all, must not reach Samsung's 2023 kernel drivers. The service sees the decoder's five devices, no files, no network, and has no capabilities. A crash in the maker's library ends one video.

Measured on the phone (2026-12-29), H.264 High at 30 fps, decoding as fast as possible:

| Clip | Hardware | CPU time per frame | Software (libav, 4 threads) | CPU time per frame |
|---|---|---|---|---|
| 1280x720 | 161 frames/s | 4.0 ms | 100 frames/s | 34 ms |
| 854x480 | 252 frames/s | 3.4 ms | 182 frames/s | 17 ms |
| 640x360 | 302 frames/s | 3.3 ms | not measured | |

All 180 frames of the 720p clip are the same, byte for byte, as libav's. The service takes 6 MB.

Good to know:

- libhybris needs `HYBRIS_ANDROID_SDK_VERSION=30`, and our patch for an unpatched Android libc (`buildroot/package/libhybris`).
- The flags of a decoded frame are garbage, so its end-of-stream flag means nothing before the end was sent.
- VP9 is software on this chip. The web engine asks streaming sites for H.264 when `tantravdec` is there (`buildroot/patches/webkitgtk/0002`). HEVC, VP8, MPEG-4 and H.263 are in the library too, not used yet.
- To try the software decoder instead: `systemctl stop tantraos-vdec.socket`.
