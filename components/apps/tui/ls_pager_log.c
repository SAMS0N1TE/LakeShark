#include "../../lakeshark/core/ls_mem_plain.h"
#include "ls_pager_log.h"

#include "esp_attr.h"

EXT_RAM_BSS_ATTR static ls_pager_page_t s_log[LS_PAGER_MAX];
LS_PLAIN_STATIC(s_log);
static uint16_t s_head, s_n, s_serial;
static uint32_t s_total;

int ls_pager_count(void) { return s_n; }
uint32_t ls_pager_total(void) { return s_total; }
void ls_pager_clear(void) { s_head = s_n = 0; s_total = 0; }
const ls_pager_page_t *ls_pager_at(int back)
{
    return back < 0 || back >= s_n ? NULL : &s_log[(s_head + LS_PAGER_MAX - 1 - back) % LS_PAGER_MAX];
}

static bool have(const fm_page_t *p)
{
    /* A ring holds sixteen, and two receivers may take turns. */
    for (int i = 0; i < 48 && i < s_n; i++) {
        const fm_page_t *q = &ls_pager_at(i)->p;
        if (q->ts_us == p->ts_us && q->address == p->address) return true;
    }
    return false;
}

void ls_pager_take(int n, const fm_page_t *(*at)(int))
{
    int fresh = 0;
    for (const fm_page_t *p; fresh < n && (p = at(fresh)) && !have(p); fresh++) {}
    while (fresh-- > 0) {
        const fm_page_t *p = at(fresh);
        if (!p) continue;
        s_log[s_head].p = *p;
        s_log[s_head].p.text[FM_PAGE_TEXT_MAX - 1] = 0;
        if (!++s_serial) s_serial = 1;
        s_log[s_head].serial = s_serial;
        s_head = (uint16_t)((s_head + 1) % LS_PAGER_MAX);
        if (s_n < LS_PAGER_MAX) s_n++;
        s_total++;
    }
}
