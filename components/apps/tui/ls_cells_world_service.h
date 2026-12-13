#ifndef LS_CELLS_WORLD_SERVICE_H
#define LS_CELLS_WORLD_SERVICE_H

#include "ls_cells.h"

#define CELLS_ROOT "/sdcard/maps/"
#define CELLS_WORLD "world/"
#define CELLS_BITS 8192
#define CELLS_REGION_BASE_ONLY 0x80000000u

/* The cells worker owns the card and network. TILES adds manifest, status,
   and grid jobs to that worker after its screen module is loaded. */
typedef struct {
    bool (*manifest_valid)(const char *path);
    void (*step)(void);
    void (*command)(unsigned kind, const char *code, uint32_t flags);
    void (*downloaded)(unsigned kind);
} ls_cells_world_jobs;

typedef struct {
    bool (*take)(void);
    bool (*take_reader)(void);
    void (*give)(void);
    bool (*enqueue)(unsigned kind, const char *code, uint32_t flags);
    bool (*find)(bool world, uint32_t id, uint32_t *size, uint8_t sha[32], bool *error);
    bool (*matches)(const char *path, uint64_t size, const uint8_t sha[32]);
    bool (*present)(bool world, uint32_t id);
    void (*local)(bool world, uint32_t id, char *out, size_t n);
    void (*pause)(int64_t *since);
    const uint8_t *(*state_cover)(const char *code);
    unsigned (*generation)(void);
    bool (*receiving)(void);
    bool (*entitled)(void);
    void (*message)(const char *text);
    bool (*record_read)(const char *path, uint8_t *cover, char *name, bool *queued);
    bool (*queue)(uint32_t key, const char *name, const uint8_t *cover, bool base_only);
    bool (*remove)(uint32_t key);
    void (*prepare)(void);
    bool (*fetch)(unsigned kind, const char *path);
} ls_cells_world_service;

extern const ls_cells_world_service ls_cells_world_io;
void ls_cells_world_attach(const ls_cells_world_jobs *jobs);
void ls_cells_world_init(void);

#endif
