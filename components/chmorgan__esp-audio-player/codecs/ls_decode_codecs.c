/* The compressed formats of the streaming bridge (ls_decode.c): MP3, FLAC
   and Ogg Vorbis. Apart from the WAV reader because only MUSIC plays them:
   where the firmware keeps MUSIC as a module (CONFIG_LS_APP_MODULES) they
   are built into that module, not the image. Vendor revisions and
   read-only table patches are recorded in NOTICE.md. */
#include "ls_decode.h"
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#define LS_AUDIO_COMPRESSED CONFIG_LS_MUSIC_COMPRESSED
#elif !defined(LS_AUDIO_COMPRESSED)
#define LS_AUDIO_COMPRESSED 1
#endif
#if LS_AUDIO_COMPRESSED
#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
static void *codec_malloc(size_t n) {
  return heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}
static void *codec_realloc(void *p, size_t n) {
  return heap_caps_realloc(p, n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}
static void codec_free(void *p) { heap_caps_free(p); }
#else
static void *codec_malloc(size_t n) { return malloc(n); }
static void *codec_realloc(void *p, size_t n) { return realloc(p, n); }
static void codec_free(void *p) { free(p); }
#endif
/* Redirect every vendor heap allocation. Vorbis additionally uses a bounded
   arena, including frame scratch, instead of alloca on an internal stack. */
#define malloc codec_malloc
#define realloc codec_realloc
#define free codec_free
#define MINIMP3_IMPLEMENTATION
#define MINIMP3_NO_SIMD
#define MINIMP3_NO_STDIO
#define MINIMP3_SCAN_LIMIT (256 * 1024)
#include "vendor/minimp3_ex.h"
#define DR_FLAC_IMPLEMENTATION
#define DR_FLAC_NO_SIMD
#define DR_FLAC_NO_STDIO
/* Size: forced inlining of the Rice decoder costs 25 KB of flash. */
#define DR_FLAC_NO_FORCED_INLINE
#include "vendor/dr_flac.h"
#define STB_VORBIS_NO_PUSHDATA_API
#define get_bits stb_vorbis_get_bits
#include "vendor/stb_vorbis.c"
#undef get_bits
#undef malloc
#undef realloc
#undef free

typedef struct {
  unsigned kind;
  mp3dec_ex_t *mp3;
  mp3dec_io_t io;
  drflac *flac;
  stb_vorbis *vorbis;
  void *arena;
} codec;
static size_t mp3_read(void *out, size_t n, void *ctx) {
  return fread(out, 1, n, ctx);
}
static int mp3_seek(uint64_t at, void *ctx) {
  return at > LONG_MAX ? -1 : fseek(ctx, (long)at, SEEK_SET);
}
static size_t flac_read(void *ctx, void *out, size_t n) {
  return fread(out, 1, n, ctx);
}
static drflac_bool32 flac_seek(void *ctx, int offset,
                               drflac_seek_origin origin) {
  int whence = origin == DRFLAC_SEEK_SET   ? SEEK_SET
               : origin == DRFLAC_SEEK_END ? SEEK_END
                                           : SEEK_CUR;
  return fseek(ctx, offset, whence) == 0;
}
static drflac_bool32 flac_tell(void *ctx, drflac_int64 *at) {
  long n = ftell(ctx);
  *at = n;
  return n >= 0;
}
static void c_close(void *state) {
  codec *c = state;
  if (!c)
    return;
  if (c->mp3) {
    mp3dec_ex_close(c->mp3);
    codec_free(c->mp3);
  }
  if (c->flac)
    drflac_close(c->flac);
  if (c->vorbis)
    stb_vorbis_close(c->vorbis);
  codec_free(c->arena);
  codec_free(c);
}
static void *c_open(FILE *file, const unsigned char magic[12], unsigned *kind,
                    unsigned *rate, unsigned *channels, uint64_t *frames) {
  codec *c = codec_malloc(sizeof(*c));
  if (!c)
    return NULL;
  memset(c, 0, sizeof(*c));
  if (!memcmp(magic, "fLaC", 4)) {
    c->kind = LS_DECODE_FLAC;
    c->flac = drflac_open(flac_read, flac_seek, flac_tell, file, NULL);
    if (!c->flac)
      goto fail;
    *rate = c->flac->sampleRate;
    *channels = c->flac->channels;
    *frames = c->flac->totalPCMFrameCount;
  } else if (!memcmp(magic, "OggS", 4)) {
    c->kind = LS_DECODE_VORBIS;
    c->arena = codec_malloc(768 * 1024);
    if (!c->arena)
      goto fail;
    stb_vorbis_alloc arena = {c->arena, 768 * 1024};
    int error = 0;
    c->vorbis = stb_vorbis_open_file(file, 0, &error, &arena);
    if (!c->vorbis)
      goto fail;
    stb_vorbis_info info = stb_vorbis_get_info(c->vorbis);
    *rate = info.sample_rate;
    *channels = info.channels;
    *frames = stb_vorbis_stream_length_in_samples(c->vorbis);
  } else if (!memcmp(magic, "ID3", 3) ||
             (magic[0] == 255 && (magic[1] & 224) == 224)) {
    c->kind = LS_DECODE_MP3;
    c->mp3 = codec_malloc(sizeof(*c->mp3));
    if (!c->mp3)
      goto fail;
    memset(c->mp3, 0, sizeof(*c->mp3));
    c->io = (mp3dec_io_t){mp3_read, file, mp3_seek, file};
    if (mp3dec_ex_open_cb(c->mp3, &c->io, MP3D_SEEK_TO_SAMPLE))
      goto fail;
    *rate = c->mp3->info.hz;
    *channels = c->mp3->info.channels;
    if (!*channels)
      goto fail;
    *frames = c->mp3->samples / *channels;
  } else
    goto fail;
  *kind = c->kind;
  return c;
fail:
  c_close(c);
  return NULL;
}
static size_t c_read(void *state, int16_t *pcm, size_t count,
                     unsigned channels, bool *failed) {
  codec *c = state;
  size_t got = 0;
  switch (c->kind) {
  case LS_DECODE_MP3:
    got = mp3dec_ex_read(c->mp3, pcm, count * channels) / channels;
    *failed = c->mp3->last_error != 0;
    break;
  case LS_DECODE_FLAC:
    got = (size_t)drflac_read_pcm_frames_s16(c->flac, count, pcm);
    break;
  case LS_DECODE_VORBIS:
    got = (size_t)stb_vorbis_get_samples_short_interleaved(
        c->vorbis, channels, pcm, (int)(count * channels));
    break;
  }
  return got;
}
static bool c_seek(void *state, uint64_t frame, unsigned channels) {
  codec *c = state;
  switch (c->kind) {
  case LS_DECODE_MP3:
    return mp3dec_ex_seek(c->mp3, frame * channels) == 0;
  case LS_DECODE_FLAC:
    return drflac_seek_to_pcm_frame(c->flac, frame) != 0;
  case LS_DECODE_VORBIS:
    return frame <= UINT_MAX && stb_vorbis_seek(c->vorbis, (unsigned)frame) != 0;
  }
  return false;
}
static const ls_decode_codecs_t CODECS = {c_open, c_close, c_read, c_seek};
const ls_decode_codecs_t *ls_decode_codecs(void) { return &CODECS; }
#else
const ls_decode_codecs_t *ls_decode_codecs(void) { return NULL; }
#endif
