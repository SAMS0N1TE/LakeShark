/* A folder on the card, or a .zip there as GitHub gives it, into the library
   of .sub files with its folder tree kept.

   First what is in it, then the files. Nothing is written over: a file whose
   bytes the library has is left out, another with the same name gets a number.
   A folder is renamed into place, an archive is unpacked a file at a time to a
   scratch file that takes its name only when its CRC is right, so a power cut
   costs one file; opening the same source again goes on from there.

   Like sgl_step, sgi_step does all that touches the card. */
#ifndef SUBGHZ_IMPORT_H
#define SUBGHZ_IMPORT_H

#include "subghz_lib.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum { SGI_OFF, SGI_LISTING, SGI_READING, SGI_MATCHING, SGI_READY, SGI_RUNNING,
               SGI_PAUSED, SGI_DONE, SGI_CANCELLED, SGI_FAILED } sgi_phase_t;

typedef struct {
    sgi_phase_t phase;
    bool zip;
    char source[SGL_PATH], into[64], why[72];
    uint32_t files, folders, others;            /* .sub files, folders with one, files of other kinds */
    uint64_t bytes;
    uint32_t read;                              /* of them looked into so far */
    uint32_t unsafe, locked, deep;              /* left out: a path that leads outside, packed in a way not read here, too long */
    uint32_t known, twice;                      /* the library has the same bytes; the source has them twice */
    uint32_t todo; uint64_t todo_bytes;
    uint64_t need, room;                        /* on the card */
    uint32_t done, renamed, failed; uint64_t done_bytes;
    uint32_t ms;                                /* spent on the files */
} sgi_status_t;

typedef struct {
    uint64_t (*room)(uint32_t *cluster);        /* free bytes on the card */
    void (*moved)(const char *from, const char *to);
} sgi_hooks_t;
void sgi_hooks(const sgi_hooks_t *h);

/* `into`: the name of its folder in the library, NULL for the source's own. */
bool sgi_open(const char *source, const char *into);
void sgi_into(const char *name);                /* while SGI_READY */
bool sgi_step(void);                            /* false: nothing to do, or waiting for the library */
void sgi_start(void);
void sgi_pause(bool on);
void sgi_cancel(void);
void sgi_close(void);                           /* an import on its way can go on later */
void sgi_status(sgi_status_t *out);
bool sgi_busy(void);
const sgl_model_t *sgi_model(void);
bool sgi_counts(const sgl_file_t *f);           /* is this one of the files in it? */

/* One that a power cut or a restart stopped. */
typedef struct { char source[SGL_PATH], into[64]; uint32_t done, total; } sgi_left_t;
bool sgi_left(sgi_left_t *out);                 /* reads the card */
void sgi_forget(void);

/* One name of a path, made fit for the card. False: it must not be used. */
bool sgi_clean(const char *in, size_t n, char *out, size_t cap);

#ifdef __cplusplus
}
#endif
#endif
