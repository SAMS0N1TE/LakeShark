/* @NAME@: @SUB@.
 *
 * Made by `lsdk new` from the web template: the board serves a page, a phone
 * on the same network opens it with the code on the screen, and each side
 * sees what the other does. The server is lib/lap_httpd.h; docs/SERVER.md has
 * what to keep in mind when anybody on the network can write to you.
 *
 *   lsdk sim        run it on the PC, then open http://127.0.0.1:8080
 *   lsdk install    put it on the board */
#include "lakeshark_app.h"
#include "lakeshark_ui.h"
#include "lap_httpd.h"
#include "lap_look.h"
#include "lap_qr.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PORT 8080
#define INK(c) LAP_ATTR((c) | LAP_BRIGHT, LAP_BLACK)

/* What the phone and the board share. */
static struct { int level; char word[25]; } s = { 40, "" };

/* ---- the phone's side --------------------------------------------------- */

static const char PAGE[] =
    "<!doctype html><html lang=en><meta charset=utf-8><meta name=viewport content='width=device-width'><title>@NAME@</title>"
    "<style>body{background:#000;color:#ddd;font:20px monospace;max-width:420px;margin:auto;padding:16px}"
    "input,button{font:inherit;width:100%;min-height:48px;margin:6px 0 18px;background:#111;color:#fff;border:1px solid #888}"
    "button{background:#fd4;color:#000}</style><h1>@NAME@</h1>"
    "<label>Level <b id=n></b><input id=level type=range max=100></label>"
    "<form id=f><label>A word for the screen<input id=word maxlength=24></label><button>Send</button></form><script>"
    "const $=i=>document.getElementById(i);let busy=0;"
    "async function talk(b){const r=await fetch('/state',b?{method:'POST',body:new URLSearchParams(b)}:{});const d=await r.json();"
    "$('n').textContent=d.level;if(!busy)$('level').value=d.level}"
    "$('level').onpointerdown=()=>busy=1;$('level').onpointerup=()=>busy=0;$('level').onchange=e=>talk({level:e.target.value});"
    "$('f').onsubmit=e=>{e.preventDefault();talk({word:$('word').value});$('word').value=''};"
    "talk();setInterval(()=>document.hidden||talk().catch(()=>{}),2000)</script></html>";

static lap_httpd_t web;
static void page(lap_http_t *r)
{
    char t[40];
    if (!strcmp(r->path, "/")) { lap_http_send_const(r, 200, "text/html", PAGE, sizeof(PAGE) - 1); return; }
    if (strcmp(r->path, "/state")) return;                          /* a 404 */
    if (!strcmp(r->method, "POST")) {
        /* From anybody on the network: a number is held to its range, and a
           word to what the screen can show. */
        if (lap_http_field(r->body, "level", t, sizeof(t)) > 0) { const int v = atoi(t); s.level = v < 0 ? 0 : v > 100 ? 100 : v; }
        if (lap_http_field(r->body, "word", t, sizeof(s.word)) >= 0) {
            for (char *c = t; *c; c++) if (*c < ' ' || *c > '~') *c = '?';
            memcpy(s.word, t, sizeof(s.word));
        }
    }
    lap_http_send(r, 200, "application/json", t, snprintf(t, sizeof(t), "{\"level\":%d}", s.level));
}

/* ---- the board's side --------------------------------------------------- */

static lap_qr_t qr;
static bool address(char *t, size_t cap)
{
    lap_wifi_status_t w = { .size = sizeof(w) };
    if (lap_wifi_status(&w) < 0 || (!w.connected && !w.ap_running)) return false;
    snprintf(t, cap, "http://%s:%d", w.connected ? w.ip : "192.168.4.1", PORT);
    return true;
}
static void draw(void)
{
    const int w = lap_cols(), h = lap_rows();
    char t[48];
    lap_httpd_step(&web);
    lap_clear(LAP_UI_DIM);

    const int st = lap_httpd_state(&web);
    const bool up = address(t, sizeof(t));
    lap_look_mark(0, 0, 8, 5, LAP_MARK_EDGE, INK(st == LAP_TCP_LISTENING && up ? LAP_GREEN : LAP_RED));
    lap_put_str(9, 0, "@NAME@", INK(LAP_YELLOW));
    lap_put_str(9, 1, up ? t : "Join a network in WIRELESS first", INK(LAP_WHITE));
    lap_put_str(9, 2, st == LAP_NET_EACCES ? "Phones were not let in" : st == LAP_TCP_LISTENING ? "Open to this network" : "Starting", LAP_UI_TEXT);
    if (s.word[0]) lap_put_str(9, 4, s.word, INK(LAP_MAGENTA));

    /* the level as a fader, for a finger here or one on the phone */
    const int wide = w > 90, fw = wide ? 20 : w - 4, fh = wide ? h - 9 : h - 30;
    lap_look_fader(2, 8, fw, fh, s.level, LAP_ATTR(LAP_CYAN, LAP_BLACK), INK(LAP_CYAN), LAP_UI_FAINT);
    snprintf(t, sizeof(t), "LEVEL %d", s.level);
    lap_put_str(2, 6, t, INK(LAP_CYAN));
    lap_touch_t f;
    int cw, ch;
    lap_cell_px(&cw, &ch);
    if (lap_touch(&f) && f.down && f.y0 >= 8 * ch && f.y0 < (8 + fh) * ch && f.x0 >= 2 * cw && f.x0 < (2 + fw) * cw)
        s.level = lap_look_fader_at(8, fh, f.y / ch);

    if (up && address(t, sizeof(t)) && lap_qr_make(&qr, t))
        lap_qr_draw(&qr, wide ? w - lap_qr_cols(&qr) - 4 : (w - lap_qr_cols(&qr)) / 2, wide ? 7 : h - lap_qr_rows(&qr) - 1);
}
static bool key(lap_key_t k, char ch)
{
    (void)ch;
    if (k == LAP_KEY_UP && s.level < 100) { s.level++; return true; }
    if (k == LAP_KEY_DOWN && s.level > 0) { s.level--; return true; }
    return false;
}
static void enter(void) { lap_httpd_start(&web, PORT, page); }
static void leave(void) { lap_httpd_stop(&web); }

LAP_APP(.id = "@ID@", .name = "@NAME@", .sub = "@SUB@", .version = "0.1",
        .author = "@AUTHOR@", .color = LAP_GREEN, .flags = LAP_CAP_NETWORK,
        .icon_art = { "  ______  ", " | o  o | ", " |  ..  | ", " |______| ", "   |  |   ", "@ART@" },
        .enter = enter, .leave = leave, .draw = draw, .key = key);
