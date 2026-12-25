/* The app API's voice and pager logs where no receiver is built in: empty. */
#include "ls_pager_log.h"
#include "ls_talk.h"
uint32_t ls_talk_seq(void) { return 0; }
uint32_t ls_talk_now(void) { return 0; }
int ls_talk_count(void) { return 0; }
const ls_talk_t *ls_talk_at(int back) { (void)back; return 0; }
bool ls_talk_live(const ls_talk_t *t, uint32_t now_ms) { (void)t; (void)now_ms; return false; }
const ls_pager_page_t *ls_pager_at(int back) { (void)back; return 0; }
