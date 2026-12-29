# Hardware video decoding through libhybris (first test, 2026-12-29)

MediaTek's own decoder library runs on TantraOS, unchanged, loaded by libhybris. No Android service is running.

| Clip (H.264 High, 30 fps) | Hardware | CPU time per frame | Software (libav, 4 threads) | CPU time per frame |
|---|---|---|---|---|
| 1280x720 | 161 frames/s | 4.0 ms | 100 frames/s | 34 ms |
| 854x480 | 252 frames/s | 3.4 ms | 182 frames/s | 17 ms |
| 640x360 | 302 frames/s | 3.3 ms | not measured | |

The output is I420, converted by the phone's display processor (MDP). Frame 100 of the 720p clip is the same, byte for byte, as libav's.

- `0001-hooks-for-an-unpatched-android-11-libc.patch`: for libhybris commit 7079712a42ea, built with android-headers 217a38e92cc6 (Halium, Android 11). Android's libc keeps its data next to the thread pointer, where glibc has other things; the functions that read it go to glibc's instead.
- `omxdec.c`: the test. It drives `libMtkOmxCore.so` with the standard OpenMAX IL 1.1.2 interface (Khronos headers). `mp4au.py` makes its input from an MP4 file.

What it needs:

- From the phone's own stock firmware, never shared: `libMtkOmxCore.so`, `libMtkOmxVdecEx.so`, `etc/mtk_omx_core.cfg` (vendor) and the libraries they need, 34 to 67 files, 9 MB. libc, libm and libdl come from `/system/lib/bootstrap`.
- `/vendor` and `/system` paths sent to where those files are (the test does it with a hook).
- `HYBRIS_ANDROID_SDK_VERSION=30`.

Good to know:

- The flags of a decoded frame are garbage, so its end-of-stream flag means nothing before the end was sent.
- VP9 is software on this chip (`OMX.MTK.VIDEO.DECODER.SW.VP9`); H.264, HEVC, VP8, MPEG-4 and H.263 are listed. Sites have to be asked for H.264.
- Next: a GStreamer element, so the Browser and other apps use it.
