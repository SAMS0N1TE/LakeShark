/* CHAT's radio threads, for tests that link the screens and no inbox. */
#include "../../components/apps/tui/ls_inbox.h"
int ls_inbox_threads(ls_inbox_thread_t *out, int max) { (void)out; (void)max; return 0; }
uint32_t ls_inbox_now(void) { return 0; }
const char *ls_inbox_net_tag(uint8_t nets) { (void)nets; return ""; }
