/* Every app module taken out of memory and brought back, in the simulator:
   LSSIM_UNLOAD=FILE lssim -s home (tools/mod_unload_check.py writes FILE from
   the link map and reads the result).

   The apps are linked in here, so "in memory" means the module's own sections.
   For each module, round after round: its screens are opened, drawn, given keys
   and closed; its release() is asked; ls_mod_refs.c reads all statics and the
   whole heap for a pointer into its sections, as the board does; what only the
   module could reach is freed; and its statics go back to what they were when
   the program started, which is what a newly loaded module has. */
#include "ls_mod_refs.h"
#include "ls_mod.h"
#include "ls_experiments.h"
#include "ls_meters.h"
#include "ls_options.h"
#include "ls_picker.h"
#include "ls_radio_select.h"
#include "ls_tui_screen.h"
#include "ls_tui_touch.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

#define MODS 48
#define RANGES 900
typedef struct {
    char id[24];
    char stays;                 /* '-' may go, 's' stays */
    bool (*release)(void);
    void (*init)(void);
    ls_mem_t mem[RANGES];
    size_t n;
    bool data[RANGES];          /* writable: restored */
    uint8_t *fresh[RANGES];
    const ls_tui_screen_t *screen[8];
    int screens, loads, gone, held, busy;
    char why[200];
} mod_t;
static mod_t *s_mod;            /* VirtualAlloc: not in the heap the scan reads */
static int s_mods;
static ls_mem_t s_data[8];
static size_t s_datas;
#define BLOCKS 3000000u
static ls_mem_t *s_block;
static uint8_t *s_mark;
static uint32_t *s_todo;
static void *plain(size_t n) { return VirtualAlloc(NULL, n, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE); }
static int by_at(const void *a, const void *b)
{
    const uintptr_t x = ((const ls_mem_t *)a)->at, y = ((const ls_mem_t *)b)->at;
    return x < y ? -1 : x > y;
}

/* First thing in main: the statics as the loader left them. */
void lssim_unload_begin(void);
void lssim_unload_begin(void)
{
    const char *path = getenv("LSSIM_UNLOAD");
    if (!path) return;
    uint8_t *base = (uint8_t *)GetModuleHandleA(NULL);
    s_mod = plain(sizeof(mod_t) * MODS);
    s_block = plain(sizeof(ls_mem_t) * BLOCKS);
    s_mark = plain(BLOCKS);
    s_todo = plain(sizeof(uint32_t) * BLOCKS);
    FILE *f = fopen(path, "r");
    if (!f) { printf("unload: no %s\n", path); exit(1); }
    char line[256];
    mod_t *m = NULL;
    while (fgets(line, sizeof(line), f)) {
        char id[24], kind;
        unsigned long long a = 0, b = 0;
        if (sscanf(line, "mod %23s %c %llx %llx", id, &kind, &a, &b) == 4) {
            m = &s_mod[s_mods++];
            snprintf(m->id, sizeof(m->id), "%s", id);
            m->stays = kind;
            m->release = a ? (bool (*)(void))(base + a) : NULL;
            m->init = b ? (void (*)(void))(base + b) : NULL;
        } else if (m && sscanf(line, "rng %c %llx %llx", &kind, &a, &b) == 3 && m->n < RANGES) {
            const uintptr_t at = (uintptr_t)(base + a);
            m->data[m->n] = kind == 'd';
            m->mem[m->n++] = (ls_mem_t){at, (size_t)b};
        } else if (m && sscanf(line, "scr %llx", &a) == 1 && m->screens < 8)
            m->screen[m->screens++] = (const ls_tui_screen_t *)(base + a);
        else if (sscanf(line, "all %llx %llx", &a, &b) == 2 && s_datas < 8)
            s_data[s_datas++] = (ls_mem_t){(uintptr_t)(base + a), (size_t)b};
    }
    fclose(f);
    for (int i = 0; i < s_mods; i++)
        for (size_t r = 0; r < s_mod[i].n; r++)
            if (s_mod[i].data[r]) {
                s_mod[i].fresh[r] = plain(s_mod[i].mem[r].n);
                memcpy(s_mod[i].fresh[r], (void *)s_mod[i].mem[r].at, s_mod[i].mem[r].n);
            }
}

static size_t heap(ls_mem_t *out)
{
    size_t n = 0;
    PROCESS_HEAP_ENTRY e = {0};
    HANDLE h = GetProcessHeap();
    HeapLock(h);
    while (HeapWalk(h, &e))
        if ((e.wFlags & PROCESS_HEAP_ENTRY_BUSY) && n < BLOCKS) out[n++] = (ls_mem_t){(uintptr_t)e.lpData, e.cbData};
    HeapUnlock(h);
    qsort(out, n, sizeof(*out), by_at);
    return n;
}

static void unload(mod_t *m)
{
    m->why[0] = 0;
    ls_picker_forget();
    ls_opt_forget();
    ls_rsel_let_go();
    for (size_t r = 0; r < m->n; r++) ls_rsel_untrack_in((void *)m->mem[r].at, m->mem[r].n);
    if (!strcmp(m->id, "experiments")) { ls_meters_end(); ls_exp_screen_end(); }    /* its release() is board code */
    if (!strcmp(m->id, "tiles") && !m->gone) Sleep(10100);                          /* it is kept 10 s after use */
    if (m->release && !m->release()) { m->busy++; snprintf(m->why, sizeof(m->why), "still working"); return; }
    /* Everybody else's statics: all but the module's. */
    static ls_mem_t area[RANGES + 8];
    size_t areas = 0;
    for (size_t d = 0; d < s_datas; d++) {
        uintptr_t at = s_data[d].at;
        const uintptr_t end = at + s_data[d].n;
        for (size_t r = 0; r < m->n; r++) {
            if (!m->data[r] || m->mem[r].at < at || m->mem[r].at >= end) continue;
            if (m->mem[r].at > at) area[areas++] = (ls_mem_t){at, m->mem[r].at - at};
            at = m->mem[r].at + m->mem[r].n;
        }
        if (at < end) area[areas++] = (ls_mem_t){at, end - at};
    }
    const ls_mem_t skip[] = {{(uintptr_t)area, sizeof(area)}};
    ls_world_t w = {.area = area, .areas = areas, .block = s_block, .blocks = heap(s_block), .skip = skip, .skips = 1,
                    .mark = s_mark, .todo = s_todo};
    ls_refs_result_t r;
    if (ls_mod_refs(&w, m->mem, m->n, &r) != LS_REFS_FREE) {
        uint8_t *base = (uint8_t *)GetModuleHandleA(NULL);
        bool in_heap = true;
        for (size_t i = 0; i < s_datas; i++) if (r.holder - s_data[i].at < s_data[i].n) in_heap = false;
        m->held++;
        snprintf(m->why, sizeof(m->why), "held %s %llx value %llx", in_heap ? "heap" : "static",
                 (unsigned long long)(in_heap ? r.holder : r.holder - (uintptr_t)base), (unsigned long long)(r.value - (uintptr_t)base));
        if (m->init) m->init();
        return;
    }
    for (size_t i = 0; i < m->n; i++) if (m->data[i]) memcpy((void *)m->mem[i].at, m->fresh[i], m->mem[i].n);
    m->gone++;
}

int lssim_unload_run(void (*frame)(int));
int lssim_unload_run(void (*frame)(int))
{
    if (!s_mod) return -1;
    const char *rounds = getenv("LSSIM_UNLOAD_ROUNDS"), *only = getenv("LSSIM_UNLOAD_ONLY");
    const int home = ls_tui_screen_current();
    static const char KEYS[] = "123oqenlrsf+-w[]";
    unsigned rnd = 1;
    for (int round = 0; round < (rounds ? atoi(rounds) : 3); round++)
        for (int i = 0; i < s_mods; i++) {
            mod_t *m = &s_mod[i];
            if (only && strcmp(only, m->id)) continue;
            fprintf(stderr, "%s\n", m->id);      /* the last line names a crash */
            m->loads++;
            if (m->init) m->init();
            for (int s = 0; s < m->screens; s++) {
                const int at = ls_tui_screen_index_of(m->screen[s]);
                if (at < 0) continue;
                ls_tui_screen_show(at);
                frame(3);
                for (int k = 0; k < (round ? 24 : 0); k++) {   /* the first round only looks: a key may start a drive */
                    rnd = rnd * 1103515245u + 12345u;
                    const unsigned r = rnd >> 16;
                    if (ls_tui_screen_current() != at) ls_tui_screen_show(at);
                    if (r % 4 == 0) ls_tui_router_key(LS_TK_CHAR, KEYS[(r >> 4) % (sizeof(KEYS) - 1)]);
                    else if (r % 4 == 1) ls_tui_router_key((ls_tk_t)(LS_TK_UP + (r >> 4) % 4), 0);
                    else if (r % 4 == 2) ls_tui_router_key(LS_TK_ENTER, 0);
                    else ls_tui_router_key(LS_TK_ESC, 0);
                    frame(1);
                }
                for (int k = 0; k < 4; k++) { ls_tui_router_key(LS_TK_ESC, 0); frame(1); }
                ls_picker_close();
                ls_tui_screen_show(home);
                frame(2);
            }
            if (m->stays == '-') unload(m);
            if (!HeapValidate(GetProcessHeap(), 0, NULL)) { printf("unload: the heap is broken after %s\n", m->id); return 1; }
        }
    for (int i = 0; i < s_mods; i++) {
        const mod_t *m = &s_mod[i];
        printf("unload: %-12s loads %d gone %d held %d working %d %s\n", m->id, m->loads, m->gone, m->held, m->busy,
               m->stays == '-' ? m->why : "stays by its list");
    }
    printf("unload: done\n");
    return 0;
}
