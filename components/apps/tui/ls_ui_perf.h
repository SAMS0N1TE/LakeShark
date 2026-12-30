/* Fixed-storage TUI frame/input measurements; owned by the UI task.
 * Copy a snapshot on that task, then compute percentiles on the console. */
#ifndef LS_UI_PERF_H
#define LS_UI_PERF_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define LS_UI_PERF_N 256
/* The loop sleeps at least 5 ms: enough for every frame in five seconds. */
#define LS_UI_PERF_FPS_N 1024
typedef struct {
    uint16_t value[LS_UI_PERF_N]; /* 0.1 ms, saturated at 6553.5 ms */
    uint16_t next, count;
} ls_ui_perf_ring_t;
typedef struct {
    ls_ui_perf_ring_t frame, input;
    uint32_t finished_ms[LS_UI_PERF_FPS_N];
    uint64_t pending_us[LS_UI_PERF_N], last_frame_us;
    uint16_t fps_next, fps_count, pending_next, pending_count;
    uint32_t late_frames;
} ls_ui_perf_t;
typedef struct {
    ls_ui_perf_ring_t frame, input;
    uint32_t fps_x10, late_frames;
} ls_ui_perf_snapshot_t;

/* Reset measurement windows, preserving the since-boot late count. */
void ls_ui_perf_reset(ls_ui_perf_t *p);
void ls_ui_perf_input(ls_ui_perf_t *p, uint64_t received_us);
void ls_ui_perf_frame(ls_ui_perf_t *p, uint64_t start_us, uint64_t end_us);
void ls_ui_perf_sample(ls_ui_perf_ring_t *ring, uint64_t us);
void ls_ui_perf_snapshot(const ls_ui_perf_t *p, uint64_t now_us,
                         ls_ui_perf_snapshot_t *out);
/* Sorts only the supplied snapshot ring, nearest-rank percentile; empty=0. */
uint16_t ls_ui_perf_percentile(ls_ui_perf_ring_t *ring, unsigned percent);

/* Who had each core during one frame: the tick interrupt notes the task it
 * stopped, one tick is one millisecond. The table belongs to the frame whose
 * number it carries, so the UI starts a frame by counting up and never clears
 * what the other core may be writing. */
#define LS_UI_WHO_N 4
#define LS_UI_WHO_NAME 16
typedef struct {
    struct { const void *task; uint16_t ms; char name[LS_UI_WHO_NAME]; } who[LS_UI_WHO_N];
    uint32_t frame;
    uint16_t other_ms;            /* tasks past the first four */
    uint16_t flash_ms;            /* the cache was off: nothing ran from flash */
    uint8_t n;
} ls_ui_who_t;
/* In the tick interrupt: no calls, no flash. task NULL: the cache is off. */
__attribute__((always_inline)) static inline void ls_ui_who_tick(ls_ui_who_t *w, uint32_t frame,
                                                                 const void *task, const char *name)
{
    if (w->frame != frame) { w->n = 0; w->other_ms = w->flash_ms = 0; w->frame = frame; }
    if (!task) { w->flash_ms++; return; }
    unsigned i = 0;
    while (i < w->n && w->who[i].task != task) i++;
    if (i == LS_UI_WHO_N) { w->other_ms++; return; }
    if (i == w->n) {
        w->who[i].task = task; w->who[i].ms = 0;
        /* volatile: the copy stays a loop here, never a call out of the interrupt */
        volatile char *to = w->who[i].name;
        for (unsigned k = 0; k < LS_UI_WHO_NAME - 1; k++) to[k] = name[k];
        w->who[i].name[LS_UI_WHO_NAME - 1] = 0;
        w->n = (uint8_t)(i + 1);
    }
    w->who[i].ms++;
}

/* The longest of the first frames after a screen opened, the one that opened
 * it included. */
#define LS_UI_OPEN_FRAMES 120
typedef struct {
    int screen;
    uint16_t frames, longest;     /* counted from 1 */
    uint32_t us, part_us[4];      /* input, poll, draw, present */
    uint32_t first_present_us, body_present_us; /* router request to framebuffer */
    ls_ui_who_t who[2];
} ls_ui_open_t;
/* After each frame. True once a screen has had its first frames. */
bool ls_ui_open_frame(ls_ui_open_t *o, int screen, const uint32_t part_us[4], const ls_ui_who_t who[2],
                      uint32_t frame);
void ls_ui_open_line(const ls_ui_open_t *o, const char *screen, char *out, size_t cap);
#ifdef __cplusplus
}
#endif
#endif
