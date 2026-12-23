/* LakeShark Studio's live side of the simulator: new code into a running app,
 * the line a crash or a hang is at, what drew a cell, and the app's variables.
 *
 * Lines on stdin (lssim --feed), answers as plain lines on stdout:
 *   swap PLAN<TAB>DLL    app-sdk/simhot.py's plan: copy each variable from the
 *                        running DLL to the new one, turn pointers into the
 *                        old code to the new, and go on drawing from it
 *   who COL ROW          watch that cell for one frame: every write to it, as
 *                        addresses inside the app, first to last
 *   trace                every drawing call of one frame: name, where from, and
 *                        the cells it covers, in the order they were made
 *   mem ID RVA LEN       the image's address and bytes of it, as hex
 *   poke RVA HEX         and back
 * On its own: crash: and hang: with where the app was. Addresses are offsets
 * into the app DLL; Studio reads its debug information.
 *
 * An old DLL stays loaded: a text the app still shows may live in it.
 * Windows only, as the DLL apps are (LSSIM_DYNAMIC_APPS). */
#include "ls_lap_hot.h"
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32) && defined(LSSIM_DYNAMIC_APPS)
#include <windows.h>
#include <malloc.h>
#include "ls_tui.h"
#include "tuilib/tui_core.h"
#include "ls_lap_api.h"

#define IMAGES 256
static struct { uint8_t *base; size_t size; } images[IMAGES];
static int image_count;
static volatile LONG beat;
static DWORD ui_thread;

static size_t image_size(HMODULE m)
{
    const IMAGE_DOS_HEADER *d = (const IMAGE_DOS_HEADER *)m;
    return ((const IMAGE_NT_HEADERS *)((const char *)m + d->e_lfanew))->OptionalHeader.SizeOfImage;
}

bool ls_lap_hot_owns(const void *p, size_t n)
{
    const uintptr_t a = (uintptr_t)p;
    for (int i = 0; i < image_count; i++)
        if (a >= (uintptr_t)images[i].base && a + n <= (uintptr_t)images[i].base + images[i].size && a + n >= a) return true;
    return false;
}

/* ---- where a thread is, as the app's own frames ---- */

static int app_frames(CONTEXT at, uint32_t *rva, int cap)
{
    int n = 0;
    MEMORY_BASIC_INFORMATION mi;                        /* the stack this frame is on, whichever thread's */
    if (!VirtualQuery((void *)at.Rsp, &mi, sizeof(mi)) || mi.State != MEM_COMMIT) return 0;
    const DWORD64 lo_sp = (DWORD64)mi.BaseAddress, hi_sp = lo_sp + mi.RegionSize;
    for (int depth = 0; depth < 64 && n < cap && at.Rip; depth++) {
        if (image_count) {
            const uintptr_t lo = (uintptr_t)images[image_count - 1].base;
            /* a return address stands after its call: one back is the call's line */
            const uintptr_t pc = at.Rip - (depth ? 1 : 0);
            if (pc >= lo && pc < lo + images[image_count - 1].size) rva[n++] = (uint32_t)(pc - lo);
        }
        DWORD64 base = 0, frame = 0;
        void *data = NULL;
        RUNTIME_FUNCTION *f = RtlLookupFunctionEntry(at.Rip, &base, NULL);
        if (at.Rsp < lo_sp || at.Rsp >= hi_sp) break;
        if (f) RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, at.Rip, f, &at, &data, &frame, NULL);
        else {
            /* a leaf, or a call through a bad pointer: the return address is on
               top; further out, a frame without unwind data ends the walk */
            if (depth || at.Rsp < lo_sp || at.Rsp + 8 > hi_sp) break;
            at.Rip = *(DWORD64 *)at.Rsp;
            at.Rsp += 8;
        }
    }
    return n;
}

static int put_frames(char *out, size_t cap, const uint32_t *rva, int n)
{
    int at = 0;
    for (int i = 0; i < n && at + 12 < (int)cap; i++) at += snprintf(out + at, cap - at, "%s%lx", i ? "," : "", (unsigned long)rva[i]);
    if (!n) out[0] = 0;
    return at;
}

/* ---- which writes made a cell ---- */

#define WRITES 48
static struct { bool on; int col, row, n; struct { uint32_t rva[6]; int depth; } hit[WRITES]; } who;

static LONG CALLBACK on_exception(EXCEPTION_POINTERS *e)
{
    const DWORD code = e->ExceptionRecord->ExceptionCode;
    CONTEXT *c = e->ContextRecord;
    if (code == 0xE0004C53u) {                          /* ours: put the watch in this thread's registers */
        if (e->ExceptionRecord->NumberParameters == 1) {
            c->Dr0 = e->ExceptionRecord->ExceptionInformation[0];
            c->Dr6 = 0;
            /* enabled, on writes, four bytes; or everything off */
            c->Dr7 = c->Dr0 ? (1u | 1u << 16 | 3u << 18) : 0;
            c->ContextFlags |= CONTEXT_DEBUG_REGISTERS;
        }
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    if (code == EXCEPTION_SINGLE_STEP && (c->Dr6 & 1)) {
        c->Dr6 = 0;
        if (who.on) {
            uint32_t rva[6];
            const int n = app_frames(*c, rva, 6);
            if (n && (!who.n || who.hit[who.n - 1].depth != n || memcmp(who.hit[who.n - 1].rva, rva, (size_t)n * 4))) {
                if (who.n == WRITES) {                  /* the last ones are what shows */
                    memmove(&who.hit[1], &who.hit[2], sizeof(who.hit[0]) * (WRITES - 2));
                    who.n--;
                }
                memcpy(who.hit[who.n].rva, rva, sizeof(rva));
                who.hit[who.n++].depth = n;
            }
        }
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    if (code == EXCEPTION_ACCESS_VIOLATION || code == EXCEPTION_INT_DIVIDE_BY_ZERO || code == EXCEPTION_ILLEGAL_INSTRUCTION ||
        code == EXCEPTION_FLT_DIVIDE_BY_ZERO || code == EXCEPTION_PRIV_INSTRUCTION) {
        static LONG once;
        uint32_t rva[24];
        const int n = app_frames(*c, rva, 24);
        if (GetCurrentThreadId() != ui_thread || !n || InterlockedExchange(&once, 1)) return EXCEPTION_CONTINUE_SEARCH;
        char at[256];
        put_frames(at, sizeof(at), rva, n);
        const char *what = code == EXCEPTION_INT_DIVIDE_BY_ZERO ? "divided by zero" : code == EXCEPTION_ACCESS_VIOLATION
            ? e->ExceptionRecord->ExceptionInformation[0] == 1 ? "wrote to memory that is not there" : "read memory that is not there"
            : "ran something that is not code";
        const unsigned long long where = code == EXCEPTION_ACCESS_VIOLATION ? e->ExceptionRecord->ExceptionInformation[1] : 0;
        printf("\ncrash: %s|%llx|%s\n", what, where, at);
        fflush(stdout);
        TerminateProcess(GetCurrentProcess(), 70);
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

/* ---- what one frame draws, call by call ---- */

bool ls_lap_hot_tracing;
#define CALLS 400
#define RECTS 64
static struct call { const char *name; uint32_t rva[6]; int depth, n; short r[RECTS][4]; } *calls;
static int call_n;

void ls_lap_hot_drew(const char *name, int x, int y, int w, int h)
{
    CONTEXT c;
    uint32_t rva[6];
    if (w <= 0 || h <= 0 || !calls) return;
    RtlCaptureContext(&c);
    const int n = app_frames(c, rva, 6);
    if (!n) return;
    struct call *k = calls;
    while (k < calls + call_n && (k->depth != n || memcmp(k->rva, rva, (size_t)n * 4))) k++;
    if (k == calls + call_n) {
        if (call_n == CALLS) return;
        call_n++;
        k->name = name;
        k->depth = n;
        k->n = 0;
        memcpy(k->rva, rva, sizeof(rva));
    }
    short *r = k->r[k->n < RECTS ? k->n++ : RECTS - 1];
    /* cells put one after another along a row are one thing */
    if (k->n > 1 && h == 1 && k->r[k->n - 2][1] == y && k->r[k->n - 2][3] == 1 && k->r[k->n - 2][0] + k->r[k->n - 2][2] == x) {
        k->n--;
        k->r[k->n - 1][2] = (short)(k->r[k->n - 1][2] + w);
        return;
    }
    r[0] = (short)x; r[1] = (short)y; r[2] = (short)w; r[3] = (short)h;
}

static void say_calls(void)
{
    const tui_surface *sf = ls_tui_surface();
    const tui_rect a = ls_lap_api_area();
    for (int i = 0; i < call_n; i++) {
        char at[96];
        put_frames(at, sizeof(at), calls[i].rva, calls[i].depth);
        printf("drew: %s|%s|", calls[i].name, at);
        for (int k = 0; k < calls[i].n; k++) printf("%s%d,%d,%d,%d", k ? ";" : "", calls[i].r[k][0], calls[i].r[k][1], calls[i].r[k][2], calls[i].r[k][3]);
        printf("\n");
    }
    printf("traced: %d %d %d %d %d %d\n", a.x, a.y, a.w, a.h, sf ? sf->w : 0, sf ? sf->h : 0);
}

static void watch(const void *cell)
{
    ULONG_PTR a = (ULONG_PTR)cell;
    RaiseException(0xE0004C53u, 0, 1, &a);
}

/* ---- an app that does not come back ---- */

static DWORD WINAPI watchdog(void *arg)
{
    HANDLE ui = arg;
    LONG last = -1;
    int still = 0;
    for (;;) {
        Sleep(250);
        const LONG now = beat;
        if (now != last) { last = now; still = 0; continue; }
        if (++still < 12) continue;                     /* three seconds in one draw or one key */
        CONTEXT c;
        memset(&c, 0, sizeof(c));
        c.ContextFlags = CONTEXT_FULL;
        if (SuspendThread(ui) == (DWORD)-1) continue;
        uint32_t rva[24];
        const int n = GetThreadContext(ui, &c) ? app_frames(c, rva, 24) : 0;
        ResumeThread(ui);
        if (!n) continue;                               /* not in the app: a slow reader, or between two of its calls */
        still = -1000000;                               /* said once */
        char at[256];
        put_frames(at, sizeof(at), rva, n);
        /* stdout belongs to the UI thread, which is not writing: it is in the app */
        printf("\nhang: %s\n", at);
        fflush(stdout);
    }
    return 0;
}

void ls_lap_hot_image(void *module)
{
    if (image_count < IMAGES) {
        images[image_count].base = module;
        images[image_count++].size = image_size(module);
    }
    if (image_count == 1) {
        HANDLE me = NULL;
        ui_thread = GetCurrentThreadId();
        AddVectoredExceptionHandler(1, on_exception);
        SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
        DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &me,
                        THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT, FALSE, 0);
        if (me) CloseHandle(CreateThread(NULL, 0, watchdog, me, 0, NULL));
    }
}

/* ---- the swap ---- */

typedef struct { uint32_t from, to, len; } map_t;
static map_t *maps;
static int map_n;

static int by_from(const void *a, const void *b)
{
    const map_t *x = a, *y = b;
    return x->from < y->from ? -1 : x->from > y->from;
}

/* A word that points into the old image, turned to the same thing in the new. */
static bool turn(uintptr_t *w, const uint8_t *old, size_t old_size, uint8_t *new)
{
    const uintptr_t v = *w - (uintptr_t)old;
    if (v >= old_size) return false;
    int lo = 0, hi = map_n - 1, at = -1;
    while (lo <= hi) {
        const int mid = (lo + hi) / 2;
        if (maps[mid].from <= v) { at = mid; lo = mid + 1; } else hi = mid - 1;
    }
    for (int k = at; k >= 0 && k > at - 8; k--)
        if (v - maps[k].from < maps[k].len) { *w = (uintptr_t)new + maps[k].to + (v - maps[k].from); return true; }
    return false;
}

static int turn_range(void *p, size_t n, const uint8_t *old, size_t old_size, uint8_t *new)
{
    uintptr_t *w = (uintptr_t *)(((uintptr_t)p + 7) & ~(uintptr_t)7), *end = (uintptr_t *)((uint8_t *)p + n - 7);
    int turned = 0;
    for (; w < end; w++)
        if (*w - (uintptr_t)old < old_size) turned += turn(w, old, old_size, new);
    return turned;
}

static int turn_module(HMODULE m, const uint8_t *old, size_t old_size, uint8_t *new)
{
    const IMAGE_NT_HEADERS *nt = (const IMAGE_NT_HEADERS *)((const char *)m + ((const IMAGE_DOS_HEADER *)m)->e_lfanew);
    const IMAGE_SECTION_HEADER *s = IMAGE_FIRST_SECTION(nt);
    int turned = 0;
    for (int i = 0; i < nt->FileHeader.NumberOfSections; i++)
        if ((s[i].Characteristics & IMAGE_SCN_MEM_WRITE) && memcmp(s[i].Name, ".idata", 6))
            turned += turn_range((char *)m + s[i].VirtualAddress, s[i].Misc.VirtualSize, old, old_size, new);
    return turned;
}

static double number(const uint8_t *p, char kind, int size)
{
    int64_t i = 0;
    uint64_t u = 0;
    float f;
    double d;
    if (kind == 'f') { if (size == 4) { memcpy(&f, p, 4); return f; } memcpy(&d, p, 8); return d; }
    memcpy(&u, p, (size_t)size);
    if (kind == 'u' || size == 8) { memcpy(&i, &u, 8); return kind == 'u' ? (double)u : (double)i; }
    const int up = 64 - size * 8;
    return (double)((int64_t)(u << up) >> up);
}

static void put_number(uint8_t *p, char kind, int size, double v)
{
    if (kind == 'f') {
        const float f = (float)v;
        memcpy(p, size == 4 ? (const void *)&f : (const void *)&v, (size_t)size);
    } else {
        const int64_t i = v < -9.2e18 ? INT64_MIN : v > 9.2e18 ? INT64_MAX : (int64_t)v;
        memcpy(p, &i, (size_t)size);
    }
}

static void swap(const char *spec)
{
    char plan[1100], dll[1100];
    if (sscanf(spec, "%1099[^\t]\t%1099[^\n]", plan, dll) != 2) return;
    wchar_t wide[1100];
    if (!image_count) { printf("hot: no app is running\n"); return; }
    MultiByteToWideChar(CP_UTF8, 0, plan, -1, wide, 1100);
    FILE *f = _wfopen(wide, L"rb");
    MultiByteToWideChar(CP_UTF8, 0, dll, -1, wide, 1100);
    HMODULE m = f ? LoadLibraryExW(wide, NULL, LOAD_WITH_ALTERED_SEARCH_PATH) : NULL;
    ls_lap_sim_main_fn entry = m ? (ls_lap_sim_main_fn)(uintptr_t)GetProcAddress(m, "lap_main") : NULL;
    const lap_app_t *app = entry ? entry() : NULL;
    if (!app || app->magic != LAP_MAGIC) {
        if (f) fclose(f);
        printf("hot: the new code did not load (%lu)\n", GetLastError());
        return;
    }
    const char *no = ls_lap_sim_refuses(app);
    if (no) { fclose(f); FreeLibrary(m); printf("hot: fresh %s\n", no); return; }
    const uint8_t *old = images[image_count - 1].base;
    const size_t old_size = images[image_count - 1].size, new_size = image_size(m);
    uint8_t *new = (uint8_t *)m;
    char line[160];
    int cap = 0, copies = 0;
    size_t bytes = 0;
    map_n = 0;
    while (fgets(line, sizeof(line), f)) {
        unsigned a, b, n;
        char k0, k1;
        int s0, s1;
        if (sscanf(line, "C %x %x %x", &a, &b, &n) == 3) {
            if ((size_t)a + n > old_size || (size_t)b + n > new_size) continue;
            memcpy(new + b, old + a, n);
            copies++;
            bytes += n;
        } else if (sscanf(line, "N %x %x %c%d %c%d", &a, &b, &k0, &s0, &k1, &s1) == 6) {
            if ((size_t)a + 8 > old_size || (size_t)b + 8 > new_size || s0 < 1 || s0 > 8 || s1 < 1 || s1 > 8) continue;
            put_number(new + b, k1, s1, number(old + a, k0, s0));
            copies++;
        } else if (line[0] == 'H' && ls_lap_api_bytes()) {   /* a struct changed, and the app holds memory */
            fclose(f);
            FreeLibrary(m);
            printf("hot: fresh %s", line + 2);
            return;
        } else if (sscanf(line, "M %x %x %x", &a, &b, &n) == 3) {
            if (map_n == cap) {
                map_t *more = realloc(maps, sizeof(*maps) * (size_t)(cap = cap ? cap * 2 : 1024));
                if (!more) break;
                maps = more;
            }
            maps[map_n++] = (map_t){a, b, n};
        }
    }
    fclose(f);
    qsort(maps, (size_t)map_n, sizeof(*maps), by_from);

    /* everything that may still point at the old code: the app's own variables,
       its memory and the simulator's (a key table, a dialog's answer) */
    int turned = turn_module(m, old, old_size, new);
    HANDLE heap = (HANDLE)_get_heap_handle();           /* malloc's own, not the system's */
    PROCESS_HEAP_ENTRY he = {0};
    HeapLock(heap);
    while (HeapWalk(heap, &he))
        if ((he.wFlags & PROCESS_HEAP_ENTRY_BUSY) && he.lpData != (void *)maps && he.cbData >= 8)
            turned += turn_range(he.lpData, he.cbData, old, old_size, new);
    HeapUnlock(heap);
    turned += turn_module(GetModuleHandleW(NULL), old, old_size, new);

    /* our own notes were just turned too: the old image is still the old image */
    images[image_count - 1].base = (uint8_t *)(uintptr_t)old;
    ls_lap_hot_image(m);
    ls_lap_sim_swapped(app, m, new_size);
    printf("hot: ok %d %zu %d\n", copies, bytes, turned);
}

/* ---- lines from Studio ---- */

static int digit(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; }

bool ls_lap_hot_line(const char *line)
{
    unsigned rva, len;
    int id;
    if (!strncmp(line, "swap ", 5)) { swap(line + 5); return true; }
    if (!strncmp(line, "who ", 4)) {
        who.n = 0;
        who.on = image_count && sscanf(line + 4, "%d %d", &who.col, &who.row) == 2;
        return true;
    }
    if (!strcmp(line, "trace")) {
        if (!calls) calls = malloc(sizeof(*calls) * CALLS);
        call_n = 0;
        ls_lap_hot_tracing = calls != NULL;
        return true;
    }
    if (sscanf(line, "mem %d %x %u", &id, &rva, &len) == 3) {
        static const char HEX[] = "0123456789abcdef";
        static char out[2 * 65536 + 2];
        if (!image_count || len > 65536 || (size_t)rva + len > images[image_count - 1].size) { printf("mem: %d\n", id); return true; }
        const uint8_t *p = images[image_count - 1].base + rva;
        for (unsigned i = 0; i < len; i++) { out[2 * i] = HEX[p[i] >> 4]; out[2 * i + 1] = HEX[p[i] & 15]; }
        out[2 * len] = 0;
        printf("mem: %d %llx %s\n", id, (unsigned long long)(uintptr_t)images[image_count - 1].base, out);
        return true;
    }
    if (sscanf(line, "poke %x", &rva) == 1) {
        const char *h = strrchr(line, ' ') + 1;
        for (; image_count && digit(h[0]) >= 0 && digit(h[1]) >= 0 && rva < images[image_count - 1].size; h += 2, rva++)
            images[image_count - 1].base[rva] = (uint8_t)(digit(h[0]) << 4 | digit(h[1]));
        return true;
    }
    return false;
}

/* Once round the simulator's loop: what has not come back since is stuck. */
void ls_lap_hot_beat(void) { InterlockedIncrement(&beat); }

void ls_lap_hot_frame(void (*frame)(int))
{
    tui_surface *sf = ls_tui_surface();
    const bool look = who.on && sf && who.col >= 0 && who.row >= 0 && who.col < sf->w && who.row < sf->h;
    if (look) watch(&sf->back[who.row * sf->w + who.col]);
    frame(1);
    if (ls_lap_hot_tracing) { ls_lap_hot_tracing = false; say_calls(); }
    if (!who.on) return;
    if (look) watch(NULL);
    who.on = false;
    printf("who: %d %d", who.col, who.row);
    for (int i = 0; i < who.n; i++) {
        char at[96];
        put_frames(at, sizeof(at), who.hit[i].rva, who.hit[i].depth);
        printf("|%s", at);
    }
    printf("\n");
}

#else
bool ls_lap_hot_tracing;
void ls_lap_hot_drew(const char *call, int x, int y, int w, int h) { (void)call; (void)x; (void)y; (void)w; (void)h; }
bool ls_lap_hot_owns(const void *p, size_t n) { (void)p; (void)n; return false; }
void ls_lap_hot_image(void *module) { (void)module; }
bool ls_lap_hot_line(const char *line) { (void)line; return false; }
void ls_lap_hot_frame(void (*frame)(int)) { frame(1); }
void ls_lap_hot_beat(void) {}
#endif
