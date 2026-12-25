/* LINK's pictures: the air on 2.4 and 5 GHz with every network on its
   channel, strength over time for each of them, the Bluetooth neighbours
   with one to follow, and what runs through the remote doors. Drawing and
   its own memory of the levels only: the screen (scr_wireless.c) asks the
   radios and answers the keys. Lives in the "linkview" module. */
#ifndef LS_LINK_VIEW_H
#define LS_LINK_VIEW_H

#include <stdbool.h>
#include <stdint.h>

#include "ls_ble_heard.h"
#include "ls_rterm.h"
#include "ls_tui_ui.h"
#include "ls_wireless.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Once a frame, before drawing: a scan that is new is remembered.
   False: the module is not on the board. */
bool ls_link_feed(const ls_wireless_snapshot_t *v);

void ls_link_air(tui_surface *sf, tui_rect r, const ls_wireless_snapshot_t *v, int selected);
void ls_link_trend(tui_surface *sf, tui_rect r, const ls_wireless_snapshot_t *v, int selected);
/* The network whose name is under a finger in the last ls_link_air and the
   ls_link_trend after it, or -1. */
int ls_link_air_touch(int col, int row);

/* A Bluetooth keyboard or mouse as the screen knows it. */
typedef struct {
    uint32_t id;
    uint8_t addr[6];              /* as ls_ble_heard_t has it */
    bool saved, ready, mouse;
    char name[24];
} ls_link_hid_t;
typedef struct {
    bool available, listening;    /* there is a radio; it is asked to listen */
    const char *why;              /* when there is nothing to show */
    const ls_link_hid_t *hid;
    int hids;
    uint32_t pairing, passkey;    /* an operation under way; the digits to type */
    const char *pair_note;
} ls_link_ble_t;
typedef enum { LS_LINK_NOTHING, LS_LINK_PAIR, LS_LINK_FORGET, LS_LINK_TAKEN } ls_link_act_t;
void ls_link_ble(tui_surface *sf, tui_rect r, const ls_link_ble_t *b);
ls_link_act_t ls_link_ble_touch(int col, int row, uint32_t *hid);
bool ls_link_ble_key(int k);      /* LS_TK_UP / DOWN / PGUP / PGDN / ESC */

void ls_link_doors(tui_surface *sf, tui_rect r, const ls_rterm_status_t *st, const char *ip);
/* The door under a finger (ls_rdoor_t), or -1. */
int ls_link_doors_touch(int col, int row);

#ifdef __cplusplus
}
#endif
#endif
