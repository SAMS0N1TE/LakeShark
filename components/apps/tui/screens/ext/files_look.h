#ifndef FILES_LOOK_H
#define FILES_LOOK_H
/* A quick look inside a file: the pulses of a capture, the shape of a sound,
   a picture made small, the first lines of a text, the names in a folder, or
   the bytes themselves. It reads a little at a time: look_step() does one
   short piece of work and says whether there is more. Plain stdio, no
   screen code. */
#include <dirent.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#define LOOK_PULSES_MAX 320
#define LOOK_WAVE_MAX   128
#define LOOK_RAW_MAX    2048

typedef enum { LOOK_NONE, LOOK_FOLDER, LOOK_TEXT, LOOK_PULSES, LOOK_SOUND, LOOK_PICTURE, LOOK_BYTES, LOOK_UNREADABLE } look_kind_t;

typedef struct {
    look_kind_t kind;
    char     head[56];                /* what it is, in a few words            */
    char     raw[LOOK_RAW_MAX + 1];   /* text, bytes, or a folder's names      */
    int      raw_n;
    int32_t  pulse[LOOK_PULSES_MAX];  /* us, a mark positive, a space negative */
    int      pulses;
    float    wave[LOOK_WAVE_MAX];     /* loudest in each slice, 0..1           */
    int      waves, waves_done;
    int      dirs, files;
    uint16_t *px;                     /* RGB565, pw x ph, filled top down      */
    int      pw, ph, rows_done;
    uint32_t serial;                  /* moves when px does                    */
    /* the reader's own */
    FILE    *f;
    DIR     *d;
    long     data, data_n;
    int      step_n, channels, bits, src_w, src_h, stride, bpp;
    bool     upright, rgb565;
    char     path[416];
    uint8_t  line[4096];
} look_t;

/* `room_w` by `room_h` is the most pixels a picture may take, 0 for none. */
void look_open(look_t *l, const char *path, bool folder, uint32_t size, int room_w, int room_h);
bool look_step(look_t *l);
void look_close(look_t *l);

/* What a file is, by its name: the colour groups FILES draws. */
typedef enum { LOOK_IS_OTHER, LOOK_IS_CAPTURE, LOOK_IS_SOUND, LOOK_IS_PICTURE, LOOK_IS_MAP, LOOK_IS_TEXT, LOOK_IS_APP, LOOK_IS_FOLDER, LOOK_IS__COUNT } look_is_t;
look_is_t look_is(const char *name);

#endif
