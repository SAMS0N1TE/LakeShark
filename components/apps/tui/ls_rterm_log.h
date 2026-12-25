/* What went through the ways into the board (web screen, terminal, SSH, USB):
   bytes each way, frames, keys and taps, refused passwords, the last minute
   second by second, and who came and went. Counted where the bytes are sent
   and read; the REMOTE page draws it. */
#ifndef LS_RTERM_LOG_H
#define LS_RTERM_LOG_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum { LS_RDOOR_WEB, LS_RDOOR_TERM, LS_RDOOR_SSH, LS_RDOOR_USB, LS_RDOORS } ls_rdoor_t;
typedef enum { LS_RLOG_CAME, LS_RLOG_WENT, LS_RLOG_REFUSED } ls_rlog_what_t;

#define LS_RLOG_SECONDS 60
#define LS_RLOG_EVENTS  12

typedef struct {
    uint32_t out_bytes, in_bytes;
    uint32_t keys, taps, refused;
    uint32_t since_ms;                 /* when the one on it now came, 0: nobody */
    uint32_t ip;                       /* network byte order; 0 on USB            */
} ls_rdoor_io_t;

typedef struct {
    uint32_t at_ms, ip, stayed_ms;
    uint8_t door, what;
} ls_rlog_event_t;

typedef struct {
    ls_rdoor_io_t door[LS_RDOORS];
    uint32_t out[LS_RLOG_SECONDS], in[LS_RLOG_SECONDS];   /* bytes a second, oldest first */
    ls_rlog_event_t event[LS_RLOG_EVENTS];                /* newest first */
    int events;
} ls_rterm_log_t;

void ls_rterm_log_out(ls_rdoor_t d, uint32_t bytes);
void ls_rterm_log_in(ls_rdoor_t d, uint32_t bytes, uint32_t keys, uint32_t taps);
void ls_rterm_log_refused(ls_rdoor_t d, uint32_t ip);
/* Who is on a door now; a change is an event. Cheap, call it every turn. */
void ls_rterm_log_who(ls_rdoor_t d, bool on, uint32_t ip);
void ls_rterm_log_get(ls_rterm_log_t *out);

#ifdef __cplusplus
}
#endif
#endif
