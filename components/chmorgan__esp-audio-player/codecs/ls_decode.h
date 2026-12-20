#ifndef LS_DECODE_H
#define LS_DECODE_H
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef struct ls_decode ls_decode;
/* All decoder allocations and scratch are PSRAM. The caller keeps ownership
   of FILE and closes it only after ls_decode_close. Never called by the UI. */
ls_decode *ls_decode_open(FILE *file);
void ls_decode_close(ls_decode *d);
unsigned ls_decode_rate(const ls_decode *d);
unsigned ls_decode_channels(const ls_decode *d);
uint64_t ls_decode_frames(const ls_decode *d);
uint64_t ls_decode_position(const ls_decode *d);
const char *ls_decode_kind(const ls_decode *d);
/* Signed 16-bit interleaved source channels. No whole-file PCM allocation. */
size_t ls_decode_read(ls_decode *d,int16_t *pcm,size_t frames);
bool ls_decode_seek(ls_decode *d,uint64_t frame);
bool ls_decode_failed(const ls_decode *d);

/* MP3, FLAC and Ogg Vorbis (ls_decode_codecs.c). Only MUSIC plays them, so
   where MUSIC is a firmware module they are built into it and this is NULL
   until it has been opened; a WAV never needs them. open: magic is the
   file's first 12 bytes, NULL when it is none of these or will not open.
   read: frames, *failed set on a decoder error. */
enum { LS_DECODE_WAV, LS_DECODE_MP3, LS_DECODE_FLAC, LS_DECODE_VORBIS };
typedef struct {
  void *(*open)(FILE *file, const unsigned char magic[12], unsigned *kind,
                unsigned *rate, unsigned *channels, uint64_t *frames);
  void (*close)(void *codec);
  size_t (*read)(void *codec, int16_t *pcm, size_t frames, unsigned channels,
                 bool *failed);
  bool (*seek)(void *codec, uint64_t frame, unsigned channels);
} ls_decode_codecs_t;
const ls_decode_codecs_t *ls_decode_codecs(void);
#ifdef __cplusplus
}
#endif
#endif
