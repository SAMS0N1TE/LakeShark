#ifndef LS_RADIO_BORROW_H
#define LS_RADIO_BORROW_H

#include <stdbool.h>
#include "radio_choice.h"

typedef enum {
    LS_BORROW_FALLS = 1, LS_BORROW_DIGI, LS_BORROW_READ, LS_BORROW_CATCH,
    LS_BORROW_METERS, LS_BORROW_FOX, LS_BORROW_COMPASS, LS_BORROW_TCP, LS_BORROW_TUNE,
} ls_borrower_t;

typedef enum {
    LS_BORROW_DIRECT, LS_BORROW_FM, LS_BORROW_P25, LS_BORROW_REC, LS_BORROW_ADSB,
} ls_borrow_mode_t;

typedef enum { LS_BORROW_PENDING, LS_BORROW_READY, LS_BORROW_BUSY } ls_borrow_result_t;

/* Post or poll the foreground request. DIRECT callers acquire their lease once ready. */
#if defined(ESP_PLATFORM) || defined(LS_RADIO_BORROW_TEST)
ls_borrow_result_t ls_radio_borrow(const char *endpoint, ls_borrower_t who, ls_borrow_mode_t mode);
void ls_radio_borrow_leave(ls_borrower_t who);
bool ls_radio_borrow_active(ls_borrower_t who);
bool ls_radio_borrow_protected(const char *owner);
void ls_radio_borrow_tune(const char *endpoint, ls_borrow_mode_t mode, int screen);
#else
static inline ls_borrow_result_t ls_radio_borrow(const char *endpoint, ls_borrower_t who, ls_borrow_mode_t mode)
{ (void)endpoint; (void)who; (void)mode; return LS_BORROW_READY; }
static inline void ls_radio_borrow_leave(ls_borrower_t who) { (void)who; }
static inline bool ls_radio_borrow_active(ls_borrower_t who) { (void)who; return true; }
static inline bool ls_radio_borrow_protected(const char *owner) { (void)owner; return false; }
static inline void ls_radio_borrow_tune(const char *endpoint, ls_borrow_mode_t mode, int screen)
{ (void)endpoint; (void)mode; (void)screen; }
#endif
bool ls_radio_borrow_tick(void);
const char *ls_radio_borrow_endpoint(ls_rsel_job_t job);

/* The deferred receiver worker owns the temporary mode. A new ordinary mode
   request clears it, and its latest base mode is used when the loan ends. */
void ls_tui_radio_borrow_mode(const char *mode, bool active);
void ls_radio_borrow_receiver_changed(void);

#endif
