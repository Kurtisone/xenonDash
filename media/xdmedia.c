/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "xdmedia.h"

#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/display.h>
#include <libavutil/time.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>

#include <math.h>
#include <stdlib.h>
#include <string.h>

/* One stream of one opening of the file: video and audio each have their own, so each seeks on its own. */
typedef struct {
  AVFormatContext* fmt;
  AVCodecContext* dec;
  AVPacket* pkt;
  int stream, draining;
  int64_t origin; /* AV_TIME_BASE */
} Reader;

struct xdm_file {
  Reader video, audio;
  int has_video, has_audio;

  AVFrame *current, *next;
  int have_current, have_next, video_ended, exact;
  int64_t current_ms, next_ms, last_request_ms;
  struct SwsContext* sws;
  int sws_width, sws_height, sws_format, sws_space, sws_range;
  uint32_t width, height;    /* returned picture */
  uint32_t scaled_w, scaled_h; /* before rotation */
  uint32_t* scaled;
  int turns; /* clockwise quarter turns */

  AVFrame* samples;
  SwrContext* swr;
  int swr_format, swr_rate, swr_channels;
  float* fifo;
  int fifo_capacity, fifo_count, fifo_read;
  int64_t audio_end_ms, drop_until_ms;
};

static void reader_close(Reader* r) {
  av_packet_free(&r->pkt);
  avcodec_free_context(&r->dec);
  avformat_close_input(&r->fmt);
}

static int reader_open(Reader* r, const char* path, enum AVMediaType type) {
  AVDictionary* options = NULL;
  av_dict_set(&options, "protocol_whitelist", "file", 0); /* a playlist on the stick must not reach anything else */
  int err = avformat_open_input(&r->fmt, path, NULL, &options);
  av_dict_free(&options);
  if (err < 0 || avformat_find_stream_info(r->fmt, NULL) < 0) goto fail;
  const AVCodec* codec = NULL;
  r->stream = av_find_best_stream(r->fmt, type, -1, -1, &codec, 0);
  if (r->stream < 0 || !codec) goto fail;
  r->dec = avcodec_alloc_context3(codec);
  r->pkt = av_packet_alloc();
  if (!r->dec || !r->pkt || avcodec_parameters_to_context(r->dec, r->fmt->streams[r->stream]->codecpar) < 0) goto fail;
  r->dec->pkt_timebase = r->fmt->streams[r->stream]->time_base;
  r->dec->thread_count = 0;
  if (avcodec_open2(r->dec, codec, NULL) < 0) goto fail;
  for (unsigned i = 0; i < r->fmt->nb_streams; ++i)
    if ((int)i != r->stream) r->fmt->streams[i]->discard = AVDISCARD_ALL;
  r->origin = r->fmt->start_time == AV_NOPTS_VALUE ? 0 : r->fmt->start_time;
  return 1;
fail:
  reader_close(r);
  return 0;
}

static int reader_next(Reader* r, AVFrame* frame) {
  for (;;) {
    int err = avcodec_receive_frame(r->dec, frame);
    if (err >= 0) return 1;
    if (err != AVERROR(EAGAIN) || r->draining) return 0;
    if (av_read_frame(r->fmt, r->pkt) < 0) {
      r->draining = 1;
      avcodec_send_packet(r->dec, NULL);
      continue;
    }
    if (r->pkt->stream_index == r->stream) avcodec_send_packet(r->dec, r->pkt); /* a damaged packet is skipped */
    av_packet_unref(r->pkt);
  }
}

static void reader_seek(Reader* r, int64_t ms) {
  av_seek_frame(r->fmt, -1, r->origin + ms * 1000, AVSEEK_FLAG_BACKWARD);
  avcodec_flush_buffers(r->dec);
  r->draining = 0;
}

/* Media time of a frame; `fallback` for streams without timestamps. */
static int64_t frame_ms(const Reader* r, const AVFrame* frame, int64_t fallback) {
  if (frame->best_effort_timestamp == AV_NOPTS_VALUE) return fallback;
  const AVRational tb = r->fmt->streams[r->stream]->time_base;
  return av_rescale_q(frame->best_effort_timestamp, tb, (AVRational){1, 1000}) - r->origin / 1000;
}

/* Raw streams (.m2v, some .mpg) declare no duration: the packets are walked once, without decoding. Larger files keep
 * an unknown duration rather than delaying the opening. */
static uint32_t scanned_duration_ms(const char* path, enum AVMediaType type) {
  Reader r = {0};
  if (!reader_open(&r, path, type)) return 0;
  int64_t last = 0, summed = 0;
  if (r.fmt->pb && avio_size(r.fmt->pb) <= 512 * 1024 * 1024) {
    const AVStream* st = r.fmt->streams[r.stream];
    const int64_t start = st->start_time == AV_NOPTS_VALUE ? 0 : st->start_time;
    while (av_read_frame(r.fmt, r.pkt) >= 0) {
      if (r.pkt->stream_index == r.stream) {
        summed += r.pkt->duration;
        if (r.pkt->pts != AV_NOPTS_VALUE) last = FFMAX(last, r.pkt->pts + r.pkt->duration - start);
      }
      av_packet_unref(r.pkt);
    }
    last = av_rescale_q(FFMAX(last, summed), st->time_base, (AVRational){1, 1000});
  }
  reader_close(&r);
  return (uint32_t)FFMIN(last, (int64_t)UINT32_MAX);
}

static void picture_size(xdm_file* f, uint32_t max_width, uint32_t max_height) {
  const AVStream* st = f->video.fmt->streams[f->video.stream];
  double width = f->video.dec->width, height = f->video.dec->height;
  AVRational sar = av_guess_sample_aspect_ratio(f->video.fmt, (AVStream*)st, NULL);
  if (sar.num > 0 && sar.den > 0) width *= av_q2d(sar);
  const AVPacketSideData* matrix = av_packet_side_data_get(st->codecpar->coded_side_data, st->codecpar->nb_coded_side_data,
                                                           AV_PKT_DATA_DISPLAYMATRIX);
  if (matrix && matrix->size >= 9 * sizeof(int32_t)) {
    const double angle = av_display_rotation_get((const int32_t*)matrix->data); /* counterclockwise */
    if (!isnan(angle)) f->turns = (int)((lround(-angle / 90.0) % 4 + 4) % 4);
  }
  const double out_w = f->turns & 1 ? height : width, out_h = f->turns & 1 ? width : height;
  double fit = fmin(max_width / out_w, max_height / out_h);
  if (fit > 1.0) fit = 1.0;
  f->width = (uint32_t)fmax(2.0, floor(out_w * fit));
  f->height = (uint32_t)fmax(2.0, floor(out_h * fit));
  f->scaled_w = f->turns & 1 ? f->height : f->width;
  f->scaled_h = f->turns & 1 ? f->width : f->height;
}

xdm_file* xdm_open(const char* path, uint32_t max_width, uint32_t max_height, xdm_info* info) {
  av_log_set_level(AV_LOG_ERROR);
  xdm_file* f = calloc(1, sizeof(*f));
  if (!f) return NULL;
  f->has_video = reader_open(&f->video, path, AVMEDIA_TYPE_VIDEO);
  f->has_audio = reader_open(&f->audio, path, AVMEDIA_TYPE_AUDIO);
  if (f->has_video && (f->video.dec->width <= 0 || f->video.dec->height <= 0)) {
    reader_close(&f->video);
    f->has_video = 0;
  }
  if (!f->has_video && !f->has_audio) {
    xdm_close(f);
    return NULL;
  }
  memset(info, 0, sizeof(*info));
  const AVFormatContext* fmt = f->has_video ? f->video.fmt : f->audio.fmt;
  if (fmt->duration != AV_NOPTS_VALUE && fmt->duration > 0) info->duration_ms = (uint32_t)(fmt->duration / 1000);
  else info->duration_ms = scanned_duration_ms(path, f->has_video ? AVMEDIA_TYPE_VIDEO : AVMEDIA_TYPE_AUDIO);
  info->has_audio = f->has_audio;
  if (f->has_video) {
    picture_size(f, max_width, max_height);
    f->current = av_frame_alloc();
    f->next = av_frame_alloc();
    f->scaled = f->turns ? malloc((size_t)f->scaled_w * f->scaled_h * 4) : NULL;
    AVStream* st = f->video.fmt->streams[f->video.stream];
    const AVRational rate = av_guess_frame_rate(f->video.fmt, st, NULL);
    info->frame_rate = rate.num > 0 && rate.den > 0 ? av_q2d(rate) : 30.0;
    info->width = f->width;
    info->height = f->height;
    if (!f->current || !f->next || (f->turns && !f->scaled)) {
      xdm_close(f);
      return NULL;
    }
  }
  if (f->has_audio) f->samples = av_frame_alloc();
  f->last_request_ms = -1;
  return f;
}

static int convert(xdm_file* f, const AVFrame* frame, uint32_t* rgba) {
  int space = SWS_CS_ITU601;
  if (frame->colorspace == AVCOL_SPC_BT2020_NCL || frame->colorspace == AVCOL_SPC_BT2020_CL)
    space = SWS_CS_BT2020;
  else if (frame->colorspace == AVCOL_SPC_BT709 || (frame->colorspace == AVCOL_SPC_UNSPECIFIED && frame->height >= 720))
    space = SWS_CS_ITU709;
  const int range = frame->color_range == AVCOL_RANGE_JPEG;
  if (!f->sws || f->sws_width != frame->width || f->sws_height != frame->height || f->sws_format != frame->format ||
      f->sws_space != space || f->sws_range != range) {
    sws_freeContext(f->sws);
    f->sws = sws_getContext(frame->width, frame->height, frame->format, (int)f->scaled_w, (int)f->scaled_h, AV_PIX_FMT_RGBA,
                            SWS_BILINEAR, NULL, NULL, NULL);
    if (!f->sws) return 0;
    sws_setColorspaceDetails(f->sws, sws_getCoefficients(space), range, sws_getCoefficients(SWS_CS_DEFAULT), 1, 0, 1 << 16,
                             1 << 16);
    f->sws_width = frame->width;
    f->sws_height = frame->height;
    f->sws_format = frame->format;
    f->sws_space = space;
    f->sws_range = range;
  }
  uint8_t* plane[4] = {(uint8_t*)(f->turns ? f->scaled : rgba)};
  const int stride[4] = {(int)f->scaled_w * 4};
  sws_scale(f->sws, (const uint8_t* const*)frame->data, frame->linesize, 0, frame->height, plane, stride);
  if (!f->turns) return 1;
  const uint32_t w = f->scaled_w, h = f->scaled_h;
  for (uint32_t y = 0; y < h; ++y)
    for (uint32_t x = 0; x < w; ++x) {
      const uint32_t p = f->scaled[(size_t)y * w + x];
      if (f->turns == 1) rgba[(size_t)x * f->width + (h - 1 - y)] = p;
      else if (f->turns == 2) rgba[(size_t)(h - 1 - y) * f->width + (w - 1 - x)] = p;
      else rgba[(size_t)(w - 1 - x) * f->width + y] = p;
    }
  return 1;
}

static void video_jump(xdm_file* f, int64_t ms) {
  reader_seek(&f->video, ms);
  f->have_current = f->have_next = f->video_ended = 0;
}

static int decode_next(xdm_file* f) {
  if (!reader_next(&f->video, f->next)) return 0;
  f->next_ms = frame_ms(&f->video, f->next, f->have_current ? f->current_ms + 33 : 0);
  f->have_next = 1;
  return 1;
}

static void advance(xdm_file* f) {
  AVFrame* swap = f->current;
  f->current = f->next;
  f->next = swap;
  f->current_ms = f->next_ms;
  f->have_current = 1;
  f->have_next = 0;
}

int xdm_frame(xdm_file* f, uint32_t ms, uint32_t* rgba) {
  if (!f->has_video) return 0;
  const int64_t at = ms;
  int key_only = 0, changed = 0;
  if (!f->exact && f->last_request_ms >= 0 && (at + 5 < f->last_request_ms || at > f->last_request_ms + 3000)) {
    key_only = at < f->last_request_ms; /* rewind: a key frame per step is all that can be afforded */
    video_jump(f, at);
  }
  f->last_request_ms = at;
  f->exact = 0;
  if (!f->have_current) {
    if (!decode_next(f)) return XDM_ENDED;
    advance(f);
    changed = 1;
  }
  if (!key_only) {
    /* Catch up without holding the caller: a few frames per call, non reference ones skipped when far behind. */
    f->video.dec->skip_frame = at - f->current_ms > 500 ? AVDISCARD_NONREF : AVDISCARD_DEFAULT;
    const int64_t deadline = av_gettime_relative() + 25000;
    for (;;) {
      if (!f->have_next && !decode_next(f)) {
        f->video_ended = 1;
        break;
      }
      if (f->next_ms > at) break;
      advance(f);
      changed = 1;
      if (av_gettime_relative() > deadline) break;
    }
  }
  int flags = f->video_ended ? XDM_ENDED : 0;
  if (changed && convert(f, f->current, rgba)) flags |= XDM_PICTURE;
  return flags;
}

void xdm_seek_audio(xdm_file* f, uint32_t ms) {
  if (!f->has_audio) return;
  reader_seek(&f->audio, ms);
  f->fifo_count = f->fifo_read = 0;
  f->drop_until_ms = ms;
  f->audio_end_ms = ms;
  swr_free(&f->swr);
}

void xdm_seek(xdm_file* f, uint32_t ms) {
  if (f->has_video) {
    video_jump(f, ms);
    f->last_request_ms = -1;
    f->exact = 1;
  }
  xdm_seek_audio(f, ms);
}

/* Decodes one audio frame into the (empty) fifo. 0: ended. */
static int audio_fill(xdm_file* f) {
  AVFrame* frame = f->samples;
  if (!reader_next(&f->audio, frame)) return 0;
  const int channels = frame->ch_layout.nb_channels;
  if (!f->swr || f->swr_format != frame->format || f->swr_rate != frame->sample_rate || f->swr_channels != channels) {
    AVChannelLayout stereo = AV_CHANNEL_LAYOUT_STEREO, in = {0};
    if (frame->ch_layout.order == AV_CHANNEL_ORDER_UNSPEC)
      av_channel_layout_default(&in, channels);
    else
      av_channel_layout_copy(&in, &frame->ch_layout);
    swr_free(&f->swr);
    const int err = swr_alloc_set_opts2(&f->swr, &stereo, AV_SAMPLE_FMT_FLT, XDM_AUDIO_RATE, &in, frame->format,
                                        frame->sample_rate, 0, NULL);
    av_channel_layout_uninit(&in);
    if (err < 0 || swr_init(f->swr) < 0) return 0;
    f->swr_format = frame->format;
    f->swr_rate = frame->sample_rate;
    f->swr_channels = channels;
  }
  const int room = swr_get_out_samples(f->swr, frame->nb_samples);
  if (room > f->fifo_capacity) {
    float* bigger = realloc(f->fifo, (size_t)room * 2 * sizeof(float));
    if (!bigger) return 0;
    f->fifo = bigger;
    f->fifo_capacity = room;
  }
  uint8_t* out = (uint8_t*)f->fifo;
  const int got = swr_convert(f->swr, &out, room, (const uint8_t**)frame->extended_data, frame->nb_samples);
  f->fifo_count = got > 0 ? got : 0;
  f->fifo_read = 0;
  const int64_t start = frame_ms(&f->audio, frame, f->audio_end_ms);
  f->audio_end_ms = start + (int64_t)frame->nb_samples * 1000 / frame->sample_rate;
  if (start < f->drop_until_ms) { /* samples before the point asked for */
    int64_t skip = (f->drop_until_ms - start) * XDM_AUDIO_RATE / 1000;
    f->fifo_read = skip < f->fifo_count ? (int)skip : f->fifo_count;
  }
  return 1;
}

int xdm_audio(xdm_file* f, float* stereo, int frames, uint32_t* end_ms) {
  int done = 0;
  if (!f->has_audio) return 0;
  while (done < frames) {
    if (f->fifo_read >= f->fifo_count) {
      if (!audio_fill(f)) break;
      continue;
    }
    int n = f->fifo_count - f->fifo_read;
    if (n > frames - done) n = frames - done;
    memcpy(stereo + done * 2, f->fifo + f->fifo_read * 2, (size_t)n * 2 * sizeof(float));
    f->fifo_read += n;
    done += n;
  }
  const int64_t left_ms = (int64_t)(f->fifo_count - f->fifo_read) * 1000 / XDM_AUDIO_RATE;
  const int64_t end = f->audio_end_ms - left_ms;
  *end_ms = end > 0 ? (uint32_t)end : 0;
  return done;
}

void xdm_close(xdm_file* f) {
  if (!f) return;
  reader_close(&f->video);
  reader_close(&f->audio);
  av_frame_free(&f->current);
  av_frame_free(&f->next);
  av_frame_free(&f->samples);
  sws_freeContext(f->sws);
  swr_free(&f->swr);
  free(f->scaled);
  free(f->fifo);
  free(f);
}
