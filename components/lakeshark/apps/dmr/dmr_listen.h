#ifndef LS_DMR_LISTEN_H
#define LS_DMR_LISTEN_H
#include "dmr_watch.h"
#define DMR_ALLOW_MAX 16
typedef struct {
    unsigned slot; /* 0 both, 1 or 2 */
    int colour_code; /* -1 any */
    uint32_t hold;
    unsigned count;
    uint32_t allow[DMR_ALLOW_MAX];
    char text[128];
    /* Let an encrypted call become the audio slot. With no Basic Privacy
       key what comes out is noise, not speech: AMBE+2 bits that have been
       through a keystream synthesise as a rasp, which is what a DMR handset
       makes of a call it holds no key for. With a key the voice path takes
       the BP scramble off first, and such a call is archived only if the
       operator also switched on "Record BP decoded". Nothing else here is
       decrypted. Off unless asked for, because the default promise is
       silence. */
    bool hear_encrypted;
} dmr_listen_t;
void dmr_listen_init(dmr_listen_t *p);
bool dmr_listen_allow(dmr_listen_t *p, const char *text);
bool dmr_listen_matches(const dmr_listen_t *p, unsigned slot, const dmr_call_t *c);
unsigned dmr_listen_select(const dmr_listen_t *p, const dmr_watch_t *w, int64_t now);
uint32_t dmr_call_duration_ms(const dmr_call_t *c, int64_t now);
#endif
