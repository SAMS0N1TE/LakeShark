/* What the app loader calls on a board and its two host tests (test_lap_host,
   test_lap_service) have none of: other screens, the notice bar, the heap's marks. */
#include <stdint.h>
#include "ls_notify.h"
#include "ls_nvs_safe.h"
#include "ls_tui_screen.h"
#undef ls_mem_plain
int ls_tui_screen_index_of(const ls_tui_screen_t *screen) { (void)screen; return -1; }
void ls_notify_post_hold(const ls_notice_t *n, int seconds) { (void)n; (void)seconds; }
uint32_t ls_lap_api_host_clock(void) { return 0; }
void *ls_mem_plain(void *block) { return block; }
esp_err_t ls_nvs_run(ls_nvs_fn_t fn, void *arg, unsigned stack) { (void)stack; return fn(arg); }
