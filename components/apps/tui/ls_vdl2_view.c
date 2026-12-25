#include "ls_vdl2_view.h"

#include <stdio.h>
#include <string.h>

#include "esp_attr.h"
#include "esp_timer.h"
#include "ls_braille.h"
#include "ls_motion.h"
#include "vdl2_air.h"

#define INK(c) ls_ink_hue(TUI_ATTR((c) | TUI_BRIGHT, TUI_BLACK))
#define SPAN_US 600000000LL

typedef struct { uint32_t id, with; uint16_t n; bool air; int64_t last; } party_t;
#define PARTIES 24
EXT_RAM_BSS_ATTR static party_t s_p[PARTIES];
EXT_RAM_BSS_ATTR static vdl2_heard_t s_f[VDL2_AIR_MAX];

static uint8_t kind_hue(uint8_t k)
{
    return k == VDL2_K_DATA ? TUI_GREEN : k == VDL2_K_LINK ? TUI_YELLOW : k == VDL2_K_ACK ? TUI_CYAN : TUI_MAGENTA;
}

int ls_vdl2_draw(tui_surface *sf, tui_rect r)
{
    if (r.h < 4 || r.w < 36 || r.w > 160) return 0;
    const int64_t now = esp_timer_get_time();
    int n = 0, np = 0, aircraft = 0, stations = 0, kinds[4] = {0};
    while (n < VDL2_AIR_MAX && vdl2_air_at(n, &s_f[n]) && now - s_f[n].us <= SPAN_US) n++;
    if (!n) return 0;
    for (int i = 0; i < n; i++) {
        kinds[s_f[i].kind & 3]++;
        int k = 0;
        while (k < np && s_p[k].id != s_f[i].src) k++;
        if (k == np) {
            if (np == PARTIES) continue;
            s_p[np++] = (party_t){.id = s_f[i].src, .with = s_f[i].dst, .air = s_f[i].src_type == 1, .last = s_f[i].us};
            if (s_p[k].air) aircraft++; else stations++;
        }
        s_p[k].n++;
    }
    /* Ground stations first, then the aircraft that said most. */
    for (int i = 1; i < np; i++) {
        const party_t p = s_p[i];
        int k = i;
        for (; k > 0 && (s_p[k - 1].air > p.air || (s_p[k - 1].air == p.air && s_p[k - 1].n < p.n)); k--) s_p[k] = s_p[k - 1];
        s_p[k] = p;
    }
    char t[64];
    snprintf(t, sizeof(t), r.w < 48 ? "%d PLANES" : "%d AIRCRAFT", aircraft);
    tui_put_str(sf, r, r.x, r.y, t, INK(TUI_WHITE));
    int x = r.x + (int)strlen(t) + 2;
    snprintf(t, sizeof(t), r.w < 48 ? "%d GND" : "%d GROUND", stations);
    tui_put_str(sf, r, x, r.y, t, INK(TUI_BLUE));
    static const char *const K[4] = {"DATA", "ACK", "LINK", "OTHER"};
    x = r.x + r.w;
    for (int i = kinds[3] ? 3 : 2; i >= 0; i--) {
        snprintf(t, sizeof(t), "%s %d", K[i], kinds[i]);
        x -= (int)strlen(t) + (i == 3 || (i == 2 && !kinds[3]) ? 0 : 2);
        tui_put_str(sf, r, x, r.y, t, INK(kind_hue((uint8_t)i)));
    }
    const int lw = 8, rw = r.w >= 48 ? 12 : 4, w = r.w - lw - rw;
    const tui_rect lanes = tui_rect_make(r.x + lw, r.y + 1, w, r.h - 2);
    ls_ink_keep(lanes);
    int y = r.y + 1;
    for (int i = 0; i < np && y < r.y + r.h - 1; i++, y++) {
        uint8_t bits[160], hue[160];
        memset(bits, 0, (size_t)w);
        for (int k = n - 1; k >= 0; k--) {
            if (s_f[k].src != s_p[i].id) continue;
            const int d = w * 2 - 1 - (int)((now - s_f[k].us) * (w * 2 - 1) / SPAN_US);
            if (d < 0) continue;
            bits[d / 2] |= ls_braille_column(s_f[k].kind == VDL2_K_ACK ? 2 : 4, d & 1);
            hue[d / 2] = kind_hue(s_f[k].kind);
        }
        snprintf(t, sizeof(t), "%06lX", (unsigned long)s_p[i].id);
        tui_put_str(sf, r, r.x, y, t, INK(s_p[i].air ? TUI_WHITE : TUI_BLUE));
        for (int c = 0; c < w; c++)
            ls_braille_put(sf, lanes, lanes.x + c, y, (int16_t)(0x2800 | (bits[c] ? bits[c] : ls_braille_dot(0, 0))), bits[c] ? INK(hue[c]) : LS_ATTR_FAINT);
        if (rw > 4) snprintf(t, sizeof(t), ">%06lX%4u", (unsigned long)s_p[i].with, s_p[i].n);
        else snprintf(t, sizeof(t), "%3u", s_p[i].n);
        tui_put_str(sf, r, r.x + r.w - (int)strlen(t), y, t, now - s_p[i].last < 3000000 ? INK(TUI_GREEN) : LS_ATTR_DIM);
    }
    tui_hline(sf, r, lanes.x, y, w, '-', LS_ATTR_FAINT);
    tui_put_str(sf, r, lanes.x, y, "|10m", LS_ATTR_DIM);
    tui_put_str(sf, r, lanes.x + w / 2, y, "|5m", LS_ATTR_DIM);
    tui_put_str(sf, r, lanes.x + w - 3, y, "now", LS_ATTR_DIM);
    return y + 1 - r.y;
}
