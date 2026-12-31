/* LEARN at work: lines from the 1W into the table, the table on the card, the
   banners, and the way from a signal to the app that receives it. All of it
   on the UI task; the card and the network have a task of their own while
   there is something to do. */
#ifndef LN_RUN_H
#define LN_RUN_H

#include "ln_core.h"
#include "../ls_notify.h"

/* Once a frame from the core (ls_node_lines_core.c), and from the page. */
bool ls_learn_poll(ls_notice_t *out);
/* Asked before the module goes: false while there is work or anything that is
   not on the card. */
bool ls_learn_release(void);

ln_store_t *ln_store(void);             /* NULL without memory */
void ln_page(bool open);                /* the page is on the glass */
void ln_sync(void);                     /* ask the 1W for what is new, now */

typedef enum { LN_VIA_NONE, LN_VIA_BT, LN_VIA_WIFI } ln_via_t;
typedef struct {
    ln_via_t via;
    bool     busy;                      /* rows are coming in */
    int64_t  synced_us;                 /* the last time all of it was here, 0 never */
    bool     card;                      /* rows are kept over a restart */
    const char *trouble;                /* what stands in the way, or NULL */
} ln_state_view_t;
void ln_view(ln_state_view_t *out);

uint8_t ln_sort(void);
void ln_set_sort(uint8_t by);
bool ln_all(void);                      /* own and ignored ones are listed too */
void ln_set_all(bool on);
const char *ln_host(void);
const char *ln_key_set(void);           /* "SET" or "NONE", never the key */
bool ln_set_host(const char *ip);       /* "" for none; false: not an address of a home network */
bool ln_set_key(const char *key);

void ln_reread(void);                   /* all of the 1W's rows again */
/* A row by id; false with a sentence for the user in `msg`. */
bool ln_ignore(uint32_t id, char *msg, size_t n);       /* and back, when it is ignored */
bool ln_look(uint32_t id, char *msg, size_t n);         /* the 1W visits it next; false without a link */
bool ln_save(uint32_t id, char *msg, size_t n);         /* into FREQS */
/* Straight to it. When that cannot be, why goes to `said` and the list of
   what can comes up. */
void ln_tune(uint32_t id);
void ln_open_in(uint32_t id);
/* The app TUNE goes to, "RECEIVER NFM", or "" when nothing here receives it. */
void ln_tune_name(const ln_row_t *r, char *out, size_t n);
/* The signal the page should open on, once. 0: none. */
uint32_t ln_wanted(void);
/* What TUNE had to say, once, while the page is open; else it is a banner. */
bool ln_said(char *out, size_t n);

#endif
