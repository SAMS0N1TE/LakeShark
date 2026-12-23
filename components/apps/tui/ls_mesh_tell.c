/* What MESH tells the rest of the unit while nobody is looking at it: the
   banner for a new message and the status bar's MESH TX. In the firmware,
   because MESH's screen is a module (ls_mod.h) and both must work from boot. */
#include "ls_mesh_tell.h"

#include <stdio.h>
#include "esp_attr.h"
#include "audio/audio_events.h"
#include "bridge/ls_bridge_run.h"
#include "ls_inbox_mesh.h"
#include "ls_map_share_ui.h"
#include "ls_tui_screen.h"

extern const ls_tui_screen_t ls_scr_mesh;
EXT_RAM_BSS_ATTR static ls_mesh_msg_t s_msg_buf[LS_MESH_MAX_MSGS];
static uint32_t s_told_msg;

uint32_t ls_mesh_tell_mark(const ls_mesh_msg_t *m)
{
    if (m->id) return m->id;
    uint32_t h = (2166136261u ^ m->t) * 16777619u;
    h = (h ^ m->chan ^ (m->direct ? 0x100u : 0u)) * 16777619u;
    for (const char *c = m->peer; *c; c++) h = (h ^ (uint8_t)*c) * 16777619u;
    for (const char *c = m->text; *c; c++) h = (h ^ (uint8_t)*c) * 16777619u;
    return h;
}

static bool     s_told_init;
static uint32_t s_told_mark;
static uint32_t s_share_seen;

const char *ls_scr_mesh_tx_status(void)
{
    ls_mesh_stats_t st; ls_mesh_get_stats(&st);
    return st.running && st.tx_enabled ? (st.on_air ? "MESH TX" : "MESH ARM") : NULL;
}

bool ls_scr_mesh_notice(ls_notice_t *out)
{
    ls_scr_map_share_poll();
    ls_inbox_mesh_poll();
    ls_bridge_tick();
    out->inbox = true;
    const uint32_t seq = ls_mesh_incoming_seq();
    if (!s_told_init) {
        s_told_init = true; s_told_msg = seq;
        int n = ls_mesh_messages(s_msg_buf, LS_MESH_MAX_MSGS);
        if(n>0) s_share_seen=s_msg_buf[n-1].id;
        while (n > 0 && s_msg_buf[n - 1].mine) n--;
        if (n > 0) s_told_mark = ls_mesh_tell_mark(&s_msg_buf[n - 1]);
        return false;
    }
    if (seq == s_told_msg) return false;
    s_told_msg = seq;

    int n = ls_mesh_messages(s_msg_buf, LS_MESH_MAX_MSGS);
    bool shared=false;
    for(int i=0;i<n;i++) {
        if((int32_t)(s_msg_buf[i].id-s_share_seen)<=0) continue;
        s_share_seen=s_msg_buf[i].id;
        if(!s_msg_buf[i].mine && ls_scr_map_receive(&s_msg_buf[i],out)) shared=true;
    }
    if(shared) { out->inbox = true; return true; }
    while (n > 0 && s_msg_buf[n - 1].mine) n--;
    if (n < 1) return false;
    const ls_mesh_msg_t *m = &s_msg_buf[n - 1];
    uint32_t mark = ls_mesh_tell_mark(m);
    if (mark == s_told_mark) return false;
    s_told_mark = mark;
    EXT_RAM_BSS_ATTR static char said[sizeof(m->sender) + sizeof(m->text) + 2];
    snprintf(said, sizeof(said), "%s%s%s", m->sender, m->sender[0] ? ": " : "", m->text);
    audio_events_mesh_message(said, m->direct);

    snprintf(out->title, sizeof(out->title), "%s",
             m->direct ? "DIRECT MESSAGE" : "MESH");
    snprintf(out->body, sizeof(out->body), "%s", m->text);
    out->hue = TUI_CYAN;
    out->screen = ls_tui_screen_index_of(&ls_scr_mesh);
    return true;
}
