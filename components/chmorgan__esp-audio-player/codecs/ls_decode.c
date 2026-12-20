/* Streaming format bridge. WAV is read here; MP3, FLAC and Ogg Vorbis are
   ls_decode_codecs.c (vendor revisions and read-only table patches are
   recorded in NOTICE.md). No decoder runs on a screen callback. */
#include "ls_decode.h"
#include "../audio_wav.h"
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#define LS_AUDIO_COMPRESSED CONFIG_LS_MUSIC_COMPRESSED
#elif !defined(LS_AUDIO_COMPRESSED)
#define LS_AUDIO_COMPRESSED 1
#endif
#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
static void *codec_malloc(size_t n) {
  return heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}
static void codec_free(void *p) { heap_caps_free(p); }
#else
static void *codec_malloc(size_t n) { return malloc(n); }
static void codec_free(void *p) { free(p); }
#endif

struct ls_decode {
  FILE *file;
  unsigned kind, rate, channels;
  uint64_t frames, position;
  bool failed;
  wav_instance wav;
#if LS_AUDIO_COMPRESSED
  const ls_decode_codecs_t *codecs;
  void *codec;
#endif
  char *file_buffer;
};
ls_decode *ls_decode_open(FILE *file) {
  if (!file)
    return NULL;
  ls_decode *d = codec_malloc(sizeof(*d));
  if (!d)
    return NULL;
  memset(d, 0, sizeof(*d));
  d->file = file;
  d->file_buffer = codec_malloc(4096);
  if (!d->file_buffer || setvbuf(file, d->file_buffer, _IOFBF, 4096) ||
      fseek(file, 0, SEEK_SET))
    goto fail;
  unsigned char magic[12] = {0};
  size_t n = fread(magic, 1, sizeof(magic), file);
  rewind(file);
  if (n < 12)
    goto fail;
  if (!memcmp(magic, "RIFF", 4)) {
    d->kind = LS_DECODE_WAV;
    if (!is_wav(file, &d->wav))
      goto fail;
    d->rate = d->wav.header.SampleRate;
    d->channels = d->wav.header.NumChannels;
    d->frames = d->wav.data_bytes / d->wav.header.BlockAlign;
  }
#if LS_AUDIO_COMPRESSED
  else if ((d->codecs = ls_decode_codecs()) != NULL) {
    d->codec = d->codecs->open(file, magic, &d->kind, &d->rate, &d->channels,
                               &d->frames);
    if (!d->codec)
      goto fail;
  }
#endif
  else
    goto fail;
  if (d->channels < 1 || d->channels > 2 || d->rate < 8000 ||
      d->rate > 192000 || !d->frames)
    goto fail;
  return d;
fail:
  ls_decode_close(d);
  return NULL;
}
void ls_decode_close(ls_decode *d) {
  if (!d)
    return;
#if LS_AUDIO_COMPRESSED
  if (d->codec)
    d->codecs->close(d->codec);
#endif
  if (d->file_buffer) {
    setvbuf(d->file, NULL, _IONBF, 0);
    codec_free(d->file_buffer);
  }
  codec_free(d);
}
unsigned ls_decode_rate(const ls_decode *d) { return d ? d->rate : 0; }
unsigned ls_decode_channels(const ls_decode *d) { return d ? d->channels : 0; }
uint64_t ls_decode_frames(const ls_decode *d) { return d ? d->frames : 0; }
uint64_t ls_decode_position(const ls_decode *d) { return d ? d->position : 0; }
const char *ls_decode_kind(const ls_decode *d) {
  static const char *const names[] = {"WAV", "MP3", "FLAC", "OGG"};
  return d ? names[d->kind] : "";
}
bool ls_decode_failed(const ls_decode *d) { return d && d->failed; }
size_t ls_decode_read(ls_decode *d, int16_t *pcm, size_t count) {
  if (!d || !pcm || !count || count > INT_MAX / 2 || d->failed ||
      d->position >= d->frames)
    return 0;
  if (count > d->frames - d->position)
    count = (size_t)(d->frames - d->position);
  size_t got = 0;
  if (d->kind == LS_DECODE_WAV) {
    got = fread(pcm, d->channels * sizeof(*pcm), count, d->file);
    d->failed = got < count;
  }
#if LS_AUDIO_COMPRESSED
  else if (d->codec)
    got = d->codecs->read(d->codec, pcm, count, d->channels, &d->failed);
#endif
  if (!got && d->position < d->frames)
    d->failed = true;
  d->position += got;
  return got;
}
bool ls_decode_seek(ls_decode *d, uint64_t frame) {
  if (!d)
    return false;
  if (frame > d->frames)
    frame = d->frames;
  bool ok = false;
  if (frame == d->frames) {
    d->position = frame;
    d->failed = false;
    return true;
  }
  if (d->kind == LS_DECODE_WAV) {
    uint64_t at = (uint64_t)d->wav.data_offset + frame * d->channels * 2;
    ok = at <= LONG_MAX && fseek(d->file, (long)at, SEEK_SET) == 0;
  }
#if LS_AUDIO_COMPRESSED
  else if (d->codec)
    ok = d->codecs->seek(d->codec, frame, d->channels);
#endif
  if (ok) {
    d->position = frame;
    d->failed = false;
  }
  return ok;
}
