/* SPDX-License-Identifier: GPL-3.0-or-later
 * Host media decoding for the Dashboard player: a narrow C interface over a full FFmpeg (media/ffmpeg), built as
 * libxdmedia.so (tools/media_build.py) so that it cannot clash with the reduced FFmpeg linked into the runtime. */
#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct xdm_file xdm_file;

typedef struct {
  uint32_t duration_ms; /* 0: unknown */
  uint32_t width, height; /* size of the pictures returned by xdm_frame, 0: no video */
  double frame_rate;
  int has_audio;
} xdm_info;

#define XDM_PICTURE 1 /* rgba was rewritten */
#define XDM_ENDED 2   /* no picture left after this one */
#define XDM_AUDIO_RATE 48000

/* NULL: not a readable media file. Pictures fit max_width x max_height, never enlarged. */
xdm_file* xdm_open(const char* path, uint32_t max_width, uint32_t max_height, xdm_info* info);
/* Picture shown at `ms`: width x height RGBA8 (R first). A time going backwards or far ahead jumps to a key frame. */
int xdm_frame(xdm_file* f, uint32_t ms, uint32_t* rgba);
/* Exact jump, video and audio. */
void xdm_seek(xdm_file* f, uint32_t ms);
/* Jump of the audio alone (after fast forward or rewind). */
void xdm_seek_audio(xdm_file* f, uint32_t ms);
/* Up to `frames` stereo float frames at XDM_AUDIO_RATE; *end_ms = media time following the last one. 0: ended. */
int xdm_audio(xdm_file* f, float* stereo, int frames, uint32_t* end_ms);
void xdm_close(xdm_file* f);

#ifdef __cplusplus
}
#endif
