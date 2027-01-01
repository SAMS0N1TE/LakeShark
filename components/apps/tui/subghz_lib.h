/* The .sub files on the card as one library: folders as deep as they come,
   thousands of files, and one index file beside them so that the next start
   reads names and facts from there and not from the files.

   sgl_step() does the work in small pieces and is the only thing here that
   touches the card: the board calls it from a task, the bench from a frame.
   Everything else reads or changes memory, between sgl_lock and sgl_unlock. */
#ifndef SUBGHZ_LIB_H
#define SUBGHZ_LIB_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "subghz_keys.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SGL_PATH        192         /* a whole path, with its end */
#define SGL_NAME        96          /* one name in it */
#define SGL_FILES_MAX   24000
#define SGL_FOLDERS_MAX 4000
#define SGL_NONE        0xffffu
#define SGL_PROTOS      120
#define SGL_RECENT      24
/* A file this long holds more edges than can be sent (ten characters each at
   the most), so only its header is read: a tenth of a big collection's files
   is four fifths of its bytes. */
#define SGL_WHOLE_BYTES (LS_TX_UNLOCKED ? 786432u : 49152u)

enum { SGM_NONE, SGM_OOK, SGM_FSK, SGM_IQ, SGM_OTHER };     /* modulation */
/* Why a file cannot be sent; 0 when it can, by any radio that tunes there. */
enum { SGW_OK, SGW_ROLLING, SGW_NO_TIMING, SGW_BAD_KEY, SGW_MANY, SGW_FEW, SGW_LONG,
       SGW_BROKEN, SGW_PRESET, SGW_NO_FREQ, SGW_UNREAD, SGW_COUNT };

enum { SGF_FACTS = 1, SGF_CRC = 2, SGF_DEAD = 4, SGF_FAV = 8, SGF_SEEN = 16, SGF_KEY = 32, SGF_NEW = 64 };
typedef struct {
    uint32_t name;                  /* into the names */
    uint32_t size, mtime, freq_hz, crc;
    uint16_t folder, next;          /* the next file in that folder */
    uint16_t edges;                 /* or a key's bits */
    uint8_t  proto, mod, why, flags;
} sgl_file_t;

enum { SGD_DEAD = 1, SGD_LISTED = 2, SGD_SEEN = 4, SGD_MADE = 8 };
typedef struct {
    uint32_t name;
    uint16_t parent, child, next, first;    /* folders in it, beside it; its files */
    uint16_t files, total;                  /* in it; with those below */
    uint8_t  flags;
} sgl_folder_t;

typedef struct {
    sgl_file_t   *file;
    sgl_folder_t *folder;
    char         *names;
    uint32_t files, files_cap, folders, folders_cap, names_len, names_cap;
    uint32_t dead;
    char     proto[SGL_PROTOS][24];
    int      protos;
    char     root[SGL_PATH], rec[SGL_PATH]; /* folder 0, and folder 1: REC's own, listed at the top */
    bool     full;                          /* there was more than fits */
    uint16_t deep;                          /* left out: the path is too long */
    uint32_t others;                        /* files that are no .sub */
} sgl_model_t;

typedef enum { SGL_OFF, SGL_LOADING, SGL_LISTING, SGL_READING, SGL_SAVING, SGL_READY } sgl_phase_t;
typedef struct {
    sgl_phase_t phase;
    uint32_t folders, folders_done, files, files_done;
    uint32_t ms, opened;            /* the last whole pass: how long, and how many files it opened */
    bool full;
    uint16_t deep;
} sgl_status_t;

/* One .sub read as it streams past: what its header says and whether its
   pulses can be sent, by the rules of subghz_file.h. */
typedef struct {
    subghz_file_t f;
    sgk_key_t key;
    char line[360];
    int  n;
    uint32_t at, length, crc;
    int64_t num;
    int32_t last;
    uint64_t span;
    uint8_t digits;
    bool raw, neg, over, whole, bad_line;
} sgl_reader_t;
void sgl_read_begin(sgl_reader_t *r);
void sgl_read_feed(sgl_reader_t *r, const char *data, size_t n);
/* `whole`: everything was fed, so the CRC and the pulses count. */
void sgl_read_end(sgl_reader_t *r, bool whole, sgl_file_t *out, char proto[24]);
bool sgl_mkdir(const char *path);
uint32_t sgl_crc32(uint32_t crc, const void *data, size_t n);

/* ---- a tree in memory: the library, or what is being imported */
void sgl_model_free(sgl_model_t *m);
bool sgl_model_begin(sgl_model_t *m, const char *root, const char *rec);
uint16_t sgl_add_folder(sgl_model_t *m, uint16_t parent, const char *name);
uint16_t sgl_add_file(sgl_model_t *m, uint16_t folder, const char *name);
uint16_t sgl_find_folder(const sgl_model_t *m, uint16_t parent, const char *name);
uint16_t sgl_find_file(const sgl_model_t *m, uint16_t folder, const char *name);
bool sgl_folder_path(const sgl_model_t *m, uint16_t folder, char *out, size_t n);
bool sgl_file_path(const sgl_model_t *m, uint16_t file, char *out, size_t n);
uint8_t sgl_proto(sgl_model_t *m, const char *name);
void sgl_totals(sgl_model_t *m);
/* One folder of the card into the tree. False: it could not be read. */
bool sgl_list_folder(sgl_model_t *m, uint16_t folder, bool lock);
uint16_t sgl_next_unlisted(const sgl_model_t *m, uint16_t first);
/* Reads file `id` at `path` for its facts. */
bool sgl_read_file(sgl_model_t *m, uint16_t id, const char *path, bool lock);

/* ---- the library */
/* `rec` is where REC keeps its recordings; NULL or the root itself for none. */
void sgl_open(const char *root, const char *rec);
bool sgl_step(void);                /* false: nothing left to do */
void sgl_close(void);               /* forgets it all; not while a step runs */
void sgl_status(sgl_status_t *out);
void sgl_lock(void);
void sgl_unlock(void);
sgl_model_t *sgl_model(void);
uint32_t sgl_gen(void);             /* changes when what a page shows does */
uint32_t sgl_epoch(void);           /* changes when the ids of files and folders do */

void sgl_look(uint16_t folder);     /* on the screen now: first in the queue, listed again */
void sgl_look_path(const char *path);/* the folder a file there is in */
void sgl_check_all(void);
uint16_t sgl_folder_at(const char *path);
uint16_t sgl_file_at(const char *path);
void sgl_moved(const char *from, const char *to);   /* a file or a folder, done on the card already */
void sgl_gone(const char *path);
void sgl_batch(bool on);            /* many of these two in a row: the counts are made at the end */
void sgl_favourite(uint16_t file, bool on);
void sgl_sent(const char *path);
int  sgl_recent(uint16_t *file, int cap);           /* those still there, newest first */
/* A file just written with these facts: no need to read it. */
uint16_t sgl_arrived(uint16_t folder, const char *name, const sgl_file_t *facts, const char *proto);
/* The folder of that name in `parent`, a new one if need be, and its path on
   the card, where the caller makes it. */
uint16_t sgl_make_folder(uint16_t parent, const char *name, char *path, size_t n);
void sgl_save(void);                /* the index, at the next step */
void sgl_save_now(void);            /* in the task that steps */
/* Is there a file with these bytes? */
uint16_t sgl_same_bytes(uint32_t size, uint32_t crc);
void sgl_same_reset(void);

/* ---- a page of it */
enum { SGS_NEW, SGS_OLD, SGS_NAME, SGS_FREQ, SGS_PROTO, SGS_SIZE, SGS_COUNT };
enum { SGB_ALL, SGB_315, SGB_433, SGB_868, SGB_OTHER, SGB_COUNT };
enum { SGK_ALL, SGK_ONLY_RAW, SGK_ONLY_KEY };
enum { SGV_FOLDER, SGV_ALL, SGV_FAVOURITE, SGV_RECENT };
typedef struct { uint32_t lo, hi; bool ook, fsk; } sgl_range_t;     /* what a radio here sends */
typedef struct {
    uint8_t  what;                  /* SGV_ */
    uint16_t folder;
    char     text[40];              /* search: every word in the name or the folders, or the frequency */
    uint8_t  sort, band, kind;
    uint8_t  proto;                 /* 0: any */
    bool     sendable;
    sgl_range_t range[8];
    int      ranges;
} sgl_query_t;
typedef struct { uint16_t *id; int n, cap, folders; } sgl_view_t;   /* folders first, then files */
bool sgl_view(sgl_view_t *v, const sgl_query_t *q);
void sgl_view_free(sgl_view_t *v);
int  sgl_band(uint32_t hz);
bool sgl_stamp(const char *name, uint32_t *out);    /* the time in a recording's name */
uint32_t sgl_when(const sgl_file_t *f);             /* that, or the card's date; for the library's files */
bool sgl_can_send(const sgl_file_t *f, const sgl_range_t *r, int n);
const char *sgl_why(const sgl_file_t *f);

#ifdef __cplusplus
}
#endif
#endif
