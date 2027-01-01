#ifndef LS_RADIO_BORROW_RULES_H
#define LS_RADIO_BORROW_RULES_H

#include <stdbool.h>
#include <string.h>

typedef enum {
    LS_BORROW_FREE, LS_BORROW_RECEIVER, LS_BORROW_SURVEY, LS_BORROW_FINDER,
    LS_BORROW_CLOSING, LS_BORROW_OTHER,
} ls_borrow_owner_t;

typedef enum { LS_BORROW_USE, LS_BORROW_WAIT, LS_BORROW_SUSPEND, LS_BORROW_DENY } ls_borrow_step_t;

static inline ls_borrow_owner_t ls_borrow_owner(const char *owner)
{
    if (!owner || !*owner) return LS_BORROW_FREE;
    if (!strcmp(owner, "fm") || !strcmp(owner, "p25") || !strcmp(owner, "adsb") ||
        !strcmp(owner, "rec")) return LS_BORROW_RECEIVER;
    if (!strcmp(owner, "rfsurvey")) return LS_BORROW_SURVEY;
    if (!strcmp(owner, "fox-hunt") || !strncmp(owner, "compass-", 8)) return LS_BORROW_FINDER;
    if (!strcmp(owner, "falls") || !strcmp(owner, "CATCH")) return LS_BORROW_CLOSING;
    return LS_BORROW_OTHER;
}

static inline ls_borrow_step_t ls_borrow_decide(ls_borrow_owner_t owner, bool same, bool protected)
{
    if (protected) return LS_BORROW_DENY;
    if (same || owner == LS_BORROW_FREE) return LS_BORROW_USE;
    if (owner == LS_BORROW_CLOSING) return LS_BORROW_WAIT;
    if (owner == LS_BORROW_OTHER) return LS_BORROW_DENY;
    return LS_BORROW_SUSPEND;
}

#endif
