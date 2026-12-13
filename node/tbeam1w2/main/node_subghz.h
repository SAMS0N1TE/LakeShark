/* SUB-GHZ capture metadata shared by census, storage, replay and the OLED. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define SUB_EDGES 2048
#define SUB_FILES 24
#define SUB_REPEAT_MAX 8
#define SUB_PLOT 124

typedef struct {
    uint32_t hz, baud, dev, key, min_us;
    unsigned n;
    char proto[14], value[26];
} sub_signal_t;

typedef struct {
    char file[33];
    sub_signal_t signal;
    uint8_t plot[SUB_PLOT];
} sub_saved_t;

typedef struct {
    unsigned done, total;
    bool armed, hot, sending;
    int dbm;
    uint32_t id;
    char file[33], result[19];
} sub_tx_view_t;

void sub_init(void);
void sub_tick(void);
int sub_save_result(uint32_t id, uint32_t since);
void sub_census_setup(void);
void sub_cmd(int argc, char **argv);
void sub_replay_run(volatile bool *stop);
void sub_replay_stop(void);
void sub_replay_abort(const char *why);
bool sub_plot(unsigned slot, uint32_t id, uint8_t out[SUB_PLOT], unsigned *us);
unsigned sub_saved_count(void);
bool sub_saved_get(unsigned i, sub_saved_t *out);
sub_tx_view_t sub_tx_view(void);

/* Portable functions, also exercised against the P4's decoder and file tests. */
void sub_describe(const int32_t *edges, sub_signal_t *s, void *workspace);
size_t sub_workspace_bytes(void);
bool sub_write(const char *path, const sub_signal_t *s, const int32_t *edges);
bool sub_load(const char *path, sub_signal_t *s, int32_t *edges, char *line);
size_t sub_iq(const sub_signal_t *s, const int32_t *edges, uint32_t *rate, int8_t *iq, size_t cap);
