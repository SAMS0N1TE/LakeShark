/* The map: a PMTiles archive, libcarto, and a viewport over both. */

#ifndef LS_MAP_H
#define LS_MAP_H

#include <stdbool.h>
#include <stdint.h>

/* carto_label, which ls_map_labels hands back. */
#include "carto/label.h"
#include "tuilib/tui_core.h"

#ifdef __cplusplus
extern "C" {
#endif

bool ls_map_begin(int px_w, int px_h);
/* carto-idle owns FIELD and services UI scratch requests between frames. */
void ls_map_worker_start(void);
void ls_map_worker_step(void);
bool ls_map_worker_active(void);
enum { LS_MAP_PICTURE, LS_MAP_FIELD, LS_MAP_WARP, LS_MAP_CELLS, LS_MAP_OUTLINE, LS_MAP_MIX, LS_MAP_BUFFERS };
void *ls_map_buffer(unsigned slot, size_t bytes);
void ls_map_buffer_release(unsigned slot);
void ls_map_buffer_return(void *old);
/* On the worker, before it takes a large piece of memory for itself: hands out what the page
   has asked for. False: a page goes without, whichever slot it is. */
bool ls_map_buffers_now(void);
/* On the worker: the bytes a slot waits for, 0 when none; and what lies ready is given back. */
size_t ls_map_buffer_wants(unsigned slot);
void ls_map_buffers_drop(void);
void ls_map_buffer_put(unsigned slot, void *block, size_t bytes);    /* a block of that many bytes for it */
/* A page has waited for one for a third of a second: there is no piece that long. The
   worker asks the closed apps and TIME MACHINE by itself then. Any task. */
bool ls_map_buffers_short(void);
/* On the worker, for as long as there is not enough: asks them every three seconds. */
void ls_map_ask_room(void);
/* UI-task only: shared offline basemap for the ADS-B pane. */
void ls_map_preview(tui_surface *sf, tui_rect area, double lat, double lon);
/* The frame ls_map_preview draws `area` in: its size in map pixels and the
   tile size it sets, for a caller choosing the centre and zoom beforehand. */
void ls_map_preview_frame(tui_rect area, int *pw, int *ph, int *tile_px);
bool ls_map_preview_point(double lat, double lon, tui_rect area, int *x, int *y);
void ls_map_preview_reserve(tui_rect area, int x, int y, int width);
void ls_map_preview_labels(tui_surface *sf, tui_rect area);
void ls_map_preview_leave(void);
/* The preview for an app: at a zoom of its own (0: as it is), with place names
   or not, its canvas open for lines (ls_map_ink.h). 0 nothing here and *why
   says so, 1 still coming, 2 all there. */
int ls_map_preview_app(tui_surface *sf, tui_rect area, double lat, double lon, int zoom, unsigned flags, const char **why);
/* The full map's aircraft layer over the preview: symbols, trails and
   callsigns, with ADS-B's own selection. Returns how many were plotted. */
typedef struct { int x, y; uint32_t icao; } ls_map_plot_t;
/* Which aircraft that picture shows, by their place in the table; NULL: all. */
extern bool (*ls_map_preview_shows)(int slot, int64_t now_us);
int ls_map_preview_air(tui_surface *sf, tui_rect area, ls_map_plot_t *plots, int max);
/* The aircraft layer draws a position while it is this young, carried along
   the track for up to the second. Here so a caller framing aircraft frames
   the ones that are drawn, where they are drawn. */
#define LS_MAP_AIR_SHOW_US   (120 * 1000000LL)
#define LS_MAP_AIR_RECKON_US  (20 * 1000000LL)
void ls_map_end(void);
/* Free the tile store and pan history, keeping the frame and the source:
   MAP calls it on leave so megabytes of tiles are not held behind other apps. */
void ls_map_trim(void);
/* Geographic viewport only; closes the libcarto archive and frees all its buffers. */
void ls_map_external_view(int px_w,int px_h);

/* Failed opens preserve the current archive. */
bool ls_map_open(const char *path);
bool ls_map_open_default(void);
bool ls_map_world_request(bool online);
/* The world source instead of an archive: tiles from the card's cache, and
   from tiles.terminalbay.com when Wi-Fi is up (ls_maptiles.h). */
bool ls_map_open_world(void);
bool ls_map_world(void);
const char *ls_map_open_error(void);
const char *ls_map_archive(void);
/* Header compatibility only; opening also validates the directory. */
const char *ls_map_check_archive(const char *path);

const char *ls_map_status(void);

void ls_map_center(double lat, double lon);
/* MAP's STYLE draws CartoCore, whose maps the archive questions below
   (ls_map_archive, ls_map_zoom_covering) know nothing about. */
bool ls_map_cartocore_style(void);
/* True once anything has centred the map this boot. */
bool ls_map_placed(void);
/* Changes with every ls_map_center: who placed the map last can tell
   whether anyone has placed it since. */
unsigned ls_map_center_serial(void);
void ls_map_follow_set(bool enabled);
bool ls_map_following(void);
/* Called from the UI with a receiver snapshot. Never interrupts a render. */
void ls_map_follow_fix(bool valid, double lat, double lon, int64_t stamp, int64_t now);

/* Where the map last actually WORKED, and how to get back to it. */

/* Which zoom, if any, actually has a tile over this point. */

int ls_map_zoom_covering(double lat, double lon);

bool ls_map_last_good(double *lat, double *lon, int *zoom);
bool ls_map_go_last_good(void);
void ls_map_get_center(double *lat, double *lon);
void ls_map_zoom_by(int dz);
/* The map's recent timeline ('carto trace'): ls_trace.h. */
#include "ls_trace.h"
int  ls_map_zoom(void);
/* The zooms ls_map_zoom_by holds the map to: the archive's lowest, up to
   three past its highest, magnified. */
void ls_map_zoom_limits(int *lo, int *hi);

/* Move in rendered frame pixels at ls_map_tile_px() per tile. Fractional
   pixels preserve pointer anchoring when the frame is scaled to the grid.
   CartoCore callers use its fixed 256-pixel tile scale. */
void ls_map_pan(double dx_px, double dy_px);

/* The rendered frame, redrawn only when the view has moved. */

const uint16_t *ls_map_render(int *w, int *h);
/* On around a render: the picture is of one given place and the centre stays
   there, also when the archive has nothing for it. Off, a fresh archive that
   does not cover the view moves the centre to its own middle. */
void ls_map_hold(bool on);

/* Which of the five things a pixel is, so a caller drawing into a character
   grid can pick a colour and a glyph without knowing libcarto's palette.
   GROUND is the background and is what "nothing here" looks like. */
typedef enum {
    LS_MAP_GROUND = 0,
    LS_MAP_WATER,
    LS_MAP_PARK,
    LS_MAP_BUILDING,
    LS_MAP_ROAD,
} ls_map_ink_t;

ls_map_ink_t ls_map_classify(uint16_t px);

/* The same answer for a run of pixels, in one call.

   A caller turning a frame into cells classifies every sub-pixel of it -
   about thirty-six thousand of them for one portrait screen - and paid a
   cross-module function call for each. `out` gets one ls_map_ink_t per
   pixel, as bytes. */
void ls_map_classify_row(const uint16_t *px, uint8_t *out, int n);

/* How many pixels a tile is drawn at.

   A caller rendering into a buffer smaller than the panel has to shrink this
   by the same factor, or the same framebuffer covers proportionally less
   ground and the map is silently zoomed in. 256 is the natural size and the
   default; the map screen sets it from its own sub-cell resolution. */
void ls_map_set_tile_px(int px);
int  ls_map_tile_px(void);
/* Roads as hairlines (the line look) instead of class-wide bars. */
void ls_map_set_thin(bool thin);

/* The place names in the frame that was last rendered. */

int ls_map_labels(const carto_label **out);

uint32_t ls_map_render_serial(void);

void ls_map_zoom_range(int *lo, int *hi);
int  ls_map_source_zoom(void);

/* Whether the frame buffer got internal RAM or fell back to PSRAM.
   The rasteriser writes every painted pixel here, so which one it is changes
   what a render costs - and a timing taken without knowing which is a
   timing of nothing. */
bool ls_map_frame_is_internal(void);

/* True while a render is part drawn.

   A render is spread over frames now - see the note in ls_map.c - so the
   frame handed back can be a picture with tiles still missing from it. A
   caller that wants to say "there is nothing here" has to know the
   difference between a frame that came back empty and one that has not
   finished arriving, because those are opposite messages. */
bool ls_map_render_busy(void);
int ls_map_render_unfinished(void);
/* The view the frame ls_map_render last handed back was drawn for. A render
   draws off to one side and the frame shown is the last finished one, so
   after a pan or a zoom this is not the centre: the screen moves the frame
   to the view until the next one is done. False when there is no frame. */
bool ls_map_render_view(double *lat, double *lon, int *zoom);

/* How much one slice of a render may do. */

void ls_map_set_step_limit(int budget_us, int max_tiles);

/* How the tile store is doing: how many tiles it holds, and how often one was wanted that it already had. */

void ls_map_tile_cache_stats(int *slots, uint32_t *hits, uint32_t *misses,
                             uint32_t *absent);

void ls_map_tile_cache_bytes(uint32_t *held, uint32_t *budget);

/* How much PSRAM the store may spend, in bytes.

   Takes effect at once and empties what is held, because the store's
   contents are exactly what the budget was spent on. Six megabytes by
   default: PSRAM is the one resource this board has spare, and a store
   smaller than the working set is not a small cache but a slow no-cache. */
void ls_map_set_cache_budget(uint32_t bytes);

/* What the last render did, for a diagnostics line and for a test:
   how many tiles the viewport covered, how many the archive actually had,
   and how long the whole frame took. */
typedef struct {
    int      tiles_wanted;
    int      tiles_drawn;
    int      tiles_waiting;   /* world source: asked for, still to arrive */
    int      tiles_under;     /* drawn from a coarser tile meanwhile */
    uint32_t render_us;
    uint32_t arena_peak;
    /* Where the render's time went, split two ways. */

    uint32_t fetch_us;    /* getting tile bytes out of the archive       */
    uint32_t raster_us;   /* parsing and drawing them                    */
    /* The largest ring the geometry scratch had to hold. The scratch
       is 65536 points and lives in PSRAM; this says how much of it a real
       archive ever needs. */
    int      scratch_peak;
} ls_map_stats_t;

void ls_map_stats(ls_map_stats_t *out);

#ifdef __cplusplus
}
#endif

#endif /* LS_MAP_H */
