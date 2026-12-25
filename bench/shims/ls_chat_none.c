/* CHAT with an empty inbox and no dictionaries, for tests of other screens. */
#include "ls_inbox.h"
#include "ls_inbox_mesh.h"
#include "ls_xlate.h"

int lap_xlate_ready(void) { return 0; }
int lap_xlate_screen(const char *utf8, int lang, char *out, size_t cap)
{
    (void)utf8; (void)lang;
    if (out && cap) out[0] = 0;
    return 0;
}
uint32_t ls_inbox_seq(void) { return 0; }
int ls_inbox_msgs(const ls_inbox_thread_t *t, ls_inbox_msg_t *out, int max)
{ (void)t; (void)out; (void)max; return 0; }
void ls_inbox_read_all(void) {}
int ls_inbox_unread(void) { return 0; }
bool ls_inbox_live(uint8_t net) { (void)net; return false; }
bool ls_inbox_tx(uint8_t net) { (void)net; return false; }
const char *ls_inbox_answer(const ls_inbox_msg_t *to, const char *text, bool *ok)
{ (void)to; (void)text; if (ok) *ok = false; return "no inbox"; }
