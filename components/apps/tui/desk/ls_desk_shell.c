/* Shell windows: drawn by the desk itself, so always live. About,
   Display Properties (ls_desk_props.c) and the Shut Down dialog. */

#include "ls_desk_priv.h"

#include <stdio.h>
#include <string.h>

#include "../../../../main/ble_hid.h"
#include "../../../../app-sdk/lib/qrcodegen.h"
#include "../ls_braille.h"
#include "../ls_rterm.h"
#include "../ls_tui_ui.h"
#include "../ls_wireless.h"
#include "esp_attr.h"
#include "esp_timer.h"

extern void hid_keyboard_observe(bool) __attribute__((weak));
extern size_t hid_list_desktop_devices(hid_device_t *, size_t) __attribute__((weak));
extern size_t hid_list_devices(hid_device_t *, size_t, uint32_t *) __attribute__((weak));
extern uint32_t hid_scan_start(unsigned) __attribute__((weak));
extern uint32_t hid_pair(uint32_t, bool) __attribute__((weak));
extern bool hid_events_next(uint32_t *, hid_event_t *) __attribute__((weak));
extern bool ls_rterm_phone_url(char *, size_t) __attribute__((weak));
extern bool settings_get_ble_at_boot(void) __attribute__((weak));
extern void settings_set_ble_at_boot(bool) __attribute__((weak));
extern bool ls_wireless_request(ls_wireless_op_t, const char *, const char *) __attribute__((weak));

enum { KB_PAGE = 4, KB_MAX = HID_CANDIDATES + HID_BONDS, KB_FIRST = 5 };
EXT_RAM_BSS_ATTR static hid_device_t s_keys[KB_MAX];
EXT_RAM_BSS_ATTR static hid_device_t s_nearby[KB_MAX];
static uint32_t s_offered[KB_MAX], s_kb_operation, s_kb_cursor;
static int s_key_count, s_key_anchor;
static int s_nearby_scroll, s_nearby_limit;
static char s_key_test[40];
static char s_kb_status[40];
static int64_t s_search_until;
static bool s_bt_start;        /* the phone link still has to be asked for */

bool dk_bt_off(void) { return settings_get_ble_at_boot && !settings_get_ble_at_boot(); }
void dk_bt_on(void)
{
    if (settings_set_ble_at_boot) settings_set_ble_at_boot(true);
    dk_keyboard_open(true);
    s_bt_start = true;
}

void dk_keyboard_open(bool scan)
{
    if (dk_open_shell(DK_SHELL_KEYBOARD, "BLUETOOTH KEYBOARD", 42, 21) < 0) return;
    if (dk_bt_off()) { s_kb_status[0] = 0; s_search_until = 0; return; }
    if (scan && hid_scan_start) {
        s_search_until = hid_scan_start(1200) ? esp_timer_get_time() + 1200000000LL : 0;
        snprintf(s_kb_status, sizeof(s_kb_status), "%s",
                 s_search_until > esp_timer_get_time() ? "Put your device in pairing mode" : "Bluetooth is busy. Try Scan again.");
        s_key_anchor = s_nearby_scroll = 0;
    }
}

void dk_keyboard_poll(bool active)
{
    /* Looking for new keyboards starts Bluetooth, so not with it switched off.
       LINK looks for keyboards too: let go once, not in every frame. */
    static bool s_looking;
    const bool off = dk_bt_off();
    const bool look = active && !off;
    if (off) {
        s_bt_start = false;
        s_search_until = 0;
    }
    if (hid_keyboard_observe && (look || s_looking)) hid_keyboard_observe(look);
    s_looking = look;
    if (s_bt_start && (!ls_wireless_request || ls_wireless_request(LS_WIRELESS_BT_START, NULL, NULL))) s_bt_start = false;
    if (!active || !hid_list_desktop_devices) return;
    s_key_count = (int)hid_list_desktop_devices(s_keys, KB_MAX);
    /* LINK may still publish recent candidates or disconnected bonds. Keep
       a live keyboard usable, but never offer pairing while switched off. */
    if (off) {
        int live = 0;
        for (int i = 0; i < s_key_count; i++)
            if (s_keys[i].saved && s_keys[i].state == HID_READY) s_keys[live++] = s_keys[i];
        s_key_count = live;
    }
    if (s_search_until && esp_timer_get_time() >= s_search_until) {
        s_search_until = 0;
        if (!s_key_count && !s_kb_operation)
            snprintf(s_kb_status, sizeof(s_kb_status), "No devices found. Tap Scan to retry.");
    }
    if (s_key_anchor >= s_key_count) s_key_anchor = 0;
    bool found = false;
    for (int i = 0; i < s_key_count; i++) {
        const hid_device_t *v = &s_keys[i];
        if (v->saved) continue;
        int slot = -1;
        bool offered = false;
        for (int j = 0; j < KB_MAX; j++) {
            if (s_offered[j] == v->id) { offered = true; break; }
            if (!s_offered[j] && slot < 0) slot = j;
        }
        if (offered) continue;
        if (slot < 0) slot = i;
        s_offered[slot] = v->id;
        if (!found) s_key_anchor = i;
        found = true;
    }
    if (found && !dk_win_shell(DK_SHELL_SHUTDOWN)) {
        dk_win_t *w = dk_win_shell(DK_SHELL_KEYBOARD);
        if (!w) {
            s_kb_status[0] = 0;
            dk_keyboard_open(false);
        } else if (w->state == LS_DESK_WIN_MIN) {
            ls_desk_raise(w->id);
        }
    }
    hid_event_t event;
    for (int n = 0; hid_events_next && n < 16 && hid_events_next(&s_kb_cursor, &event); n++) {
        if (!s_kb_operation || event.operation != s_kb_operation) continue;
        if (event.kind == HID_EV_ERROR) {
            const char *msg = "Pairing failed. Try Scan again.";
            if (event.error == HID_NO_CONNECTION_SLOT) msg = "Bluetooth connection slot is busy";
            if (event.error == HID_AUTHENTICATION_FAILED) msg = "Passkey rejected. Pair again.";
            if (event.error == HID_TIMEOUT || event.error == HID_NOT_FOUND) msg = "Device left. Wake it and retry.";
            if (event.error == HID_BOND_STORE_FULL) msg = "Bluetooth bond storage is full";
            if (event.error == HID_CANCELLED) msg = "Pairing cancelled";
            snprintf(s_kb_status, sizeof(s_kb_status), "%s", msg);
            s_kb_operation = 0;
        } else if (event.kind == HID_EV_STATE && event.state == HID_READY) {
            snprintf(s_kb_status, sizeof(s_kb_status), "Paired. Try typing or moving.");
            s_kb_operation = 0;
        }
    }
}

/* Device keys and actions are two rows tall, as is the test field. */
static tui_rect kb_rect(tui_rect c, int y) { return tui_rect_make(c.x + 1, c.y + y, c.w - 2, 2); }

typedef struct {
    int page, first, count;
    tui_rect nearby, field;
} kb_layout_t;

static kb_layout_t kb_layout(tui_rect c)
{
    kb_layout_t l = {.field = kb_rect(c, c.h - 6)};
    const int room = l.field.y - 1 - (c.y + KB_FIRST);
    /* Leave a heading, a device row and an overflow row when space permits. */
    const int key_room = room >= 5 ? room - 3 : room;
    l.page = key_room < 2 ? 0 : key_room / 2 > KB_PAGE ? KB_PAGE : key_room / 2;
    if (l.page) {
        l.first = s_key_anchor / l.page * l.page;
        const int remaining = s_key_count - l.first;
        l.count = remaining < l.page ? remaining : l.page;
    }
    const int used = l.count * 2;
    l.nearby = tui_rect_make(c.x + 1, c.y + KB_FIRST + used, c.w - 2, room - used);
    return l;
}

static void kb_button(tui_surface *sf, tui_rect clip, tui_rect r, const char *label, uint8_t hue)
{
    r = tui_rect_intersect(r, clip);
    if (r.w <= 0 || r.h <= 0) return;
    const ls_btn_t key = {.label = label};
    const bool compact = ls_tui_compact();
    ls_tui_set_compact(false);
    ls_btn_bar_grid_slot(sf, r, &key, 1, -1, LS_BTN_SLOT_SCREEN, 1, &hue);
    ls_tui_set_compact(compact);
}

static void kb_actions(tui_rect c, int page, tui_rect *scan, tui_rect *more)
{
    *scan = kb_rect(c, c.h - 3);
    *more = *scan;
    more->w = 0;
    if (page > 0 && s_key_count > page) {
        scan->w /= 2;
        more->x += scan->w + 1;
        more->w = c.w - 3 - scan->w;
    }
}

static bool kb_mouse(const hid_device_t *v)
{
    return v->saved ? v->mouse && !v->keyboard : v->appearance == 0x03c2;
}

static void kb_nearby(tui_surface *sf, tui_rect list, tui_rect clip, bool scanning)
{
    s_nearby_limit = 0;
    if (list.w <= 0 || list.h < 2) return;
    clip = tui_rect_intersect(clip, list);
    const uint64_t now = esp_timer_get_time();
    const size_t n = hid_list_devices ? hid_list_devices(s_nearby, KB_MAX, NULL) : 0;
    uint8_t order[KB_MAX];
    int nearby = 0;
    for (size_t i = 0; i < n && i < KB_MAX; i++) {
        const hid_device_t *v = &s_nearby[i];
        if (v->saved || !v->last_seen_us || now - v->last_seen_us > 30000000u) continue;
        int j = nearby++;
        while (j && s_nearby[order[j - 1]].rssi < v->rssi) {
            order[j] = order[j - 1];
            j--;
        }
        order[j] = i;
    }
    dk_fill(sf, clip, dk_attr(R_WELL));
    int visible = list.h - 1;
    const bool overflow = nearby > visible;
    if (overflow) visible--;
    if (visible > nearby) visible = nearby;
    if (visible) s_nearby_limit = nearby - visible;
    if (s_nearby_scroll > s_nearby_limit) s_nearby_scroll = s_nearby_limit;
    char label[52];
    if (overflow && visible)
        snprintf(label, sizeof(label), "%d NEARBY BLE DEVICES  %d-%d", nearby,
                 s_nearby_scroll + 1, s_nearby_scroll + visible);
    else
        snprintf(label, sizeof(label), "%d NEARBY BLE %s", nearby, nearby == 1 ? "DEVICE" : "DEVICES");
    dk_text(sf, clip, list.x + 1, list.y, label, dk_well_hue(TUI_CYAN));
    if (!nearby) {
        dk_text(sf, clip, list.x + 1, list.y + 1,
                scanning ? "Listening for advertisements" : "Scan to look for advertisements",
                dk_attr(R_WELL));
        return;
    }
    for (int i = 0; i < visible; i++) {
        const hid_device_t *v = &s_nearby[order[s_nearby_scroll + i]];
        char name[32], meter[] = "[------]";
        if (v->name[0]) snprintf(name, sizeof(name), "%s", v->name);
        else snprintf(name, sizeof(name), "BLE %02X%02X", v->address[1], v->address[0]);
        const int level = (v->rssi + 100) / 8;
        memset(meter + 1, '=', level < 0 ? 0 : level > 6 ? 6 : level);
        snprintf(label, sizeof(label), "%-16.16s %4d dBm %s", name, v->rssi, meter);
        dk_text(sf, clip, list.x + 1, list.y + 1 + i, label, dk_well_hue(TUI_GREEN));
    }
    if (overflow) {
        snprintf(label, sizeof(label), "+%d more", nearby - visible);
        dk_text(sf, clip, list.x + 1, list.y + list.h - 1, label, dk_well_hue(TUI_CYAN));
    }
}

void dk_keyboard_draw(tui_surface *sf, tui_rect c, tui_rect clip)
{
    const uint8_t art = TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLUE);
    const uint8_t keys = TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLUE);
    dk_fill(sf, clip, TUI_DEFAULT_ATTR);
    const tui_rect glass = tui_rect_intersect(clip, tui_rect_make(c.x + 1, c.y, c.w - 2, 4));
    dk_fill(sf, glass, art);
    dk_text(sf, glass, glass.x + 1, c.y,     " .--------------------.   .---.", art);
    dk_text(sf, glass, glass.x + 1, c.y + 1, " |[][][][][][][][][][]|   |:|:|", keys);
    dk_text(sf, glass, glass.x + 1, c.y + 2, " |[][][________][][][]|   |   |", keys);
    dk_text(sf, glass, glass.x + 1, c.y + 3, " '--------------------'   '---'", art);

    const char *status = !hid_list_desktop_devices ? "Bluetooth host unavailable" : s_kb_status;
    const bool off = dk_bt_off();
    if (off) status = s_key_count ? "Bluetooth off at next restart" : "Bluetooth is off: no keyboard connects";
    if (!status[0]) status = s_key_count ? "Tap a device to pair" : "Put your device in pairing mode";
    dk_text(sf, clip, c.x + 1, c.y + 4, status, TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK));

    const kb_layout_t layout = kb_layout(c);
    for (int i = 0; i < layout.count; i++) {
        const hid_device_t *v = &s_keys[layout.first + i];
        char line[64];
        const char *name = v->name[0] ? v->name : "Unnamed HID";
        const char *kind = kb_mouse(v) ? "MOUSE" : "KBD";
        const tui_rect row = kb_rect(c, KB_FIRST + i * 2);
        const tui_rect visible = tui_rect_intersect(clip, row);
        const int signal = v->rssi >= -55 ? 4 : v->rssi >= -67 ? 3 : v->rssi >= -78 ? 2 : 1;
        char meter[] = "[----]";
        memset(meter + 1, '=', (size_t)signal);
        const int room = row.w - 3;
        const bool shorten = room > 3 && dk_text_len(name) > room;
        snprintf(line, sizeof(line), "%.*s%s", shorten ? room - 3 : room, name, shorten ? "..." : "");
        if (v->saved) {
            dk_fill(sf, visible, dk_attr(R_WELL));
            dk_text(sf, visible, row.x + 1, row.y, line, dk_well_hue(TUI_GREEN));
            snprintf(line, sizeof(line), "%s  %s", kind, v->state == HID_READY ? "READY" : "SAVED");
            dk_text(sf, visible, row.x + 1, row.y + 1, line, dk_well_hue(TUI_GREEN));
        } else {
            const uint8_t hue = kb_mouse(v) ? TUI_MAGENTA : TUI_GREEN;
            kb_button(sf, clip, row, line, hue);
            snprintf(line, sizeof(line), "[%d] %s  %s", i + 1, kind, meter);
            dk_text(sf, visible, row.x + 1, row.y + 1, line, dk_well_hue(hue));
        }
    }
    if (off) dk_fill(sf, tui_rect_intersect(clip, layout.nearby), dk_attr(R_WELL));
    else kb_nearby(sf, layout.nearby, clip, s_search_until != 0);
    const tui_rect field = layout.field;
    dk_fill(sf, tui_rect_intersect(clip, field), keys);
    dk_text(sf, tui_rect_intersect(clip, field), field.x + 1, field.y,
            s_key_test[0] ? s_key_test : "Keyboard test after pairing", keys);
    tui_rect scan, more;
    kb_actions(c, layout.page, &scan, &more);
    if (off) kb_button(sf, clip, scan, "TURN BLUETOOTH ON [B]", TUI_GREEN);
    else kb_button(sf, clip, scan, "SCAN [S]", TUI_CYAN);
    if (more.w) kb_button(sf, clip, more, "MORE [M]", TUI_MAGENTA);
}

static bool kb_pair(int i)
{
    if (dk_bt_off() || i >= s_key_count || s_keys[i].saved || s_kb_operation || !hid_pair) return false;
    s_kb_operation = hid_pair(s_keys[i].id, kb_mouse(&s_keys[i]));
    snprintf(s_kb_status, sizeof(s_kb_status), "%s",
             s_kb_operation ? "Pairing. Keep the device awake." : "Bluetooth is busy. Try again.");
    return true;
}

bool dk_keyboard_tap(tui_rect c, int col, int row)
{
    const kb_layout_t layout = kb_layout(c);
    for (int i = 0; i < layout.count; i++)
        if (tui_rect_contains(kb_rect(c, KB_FIRST + i * 2), col, row)) return kb_pair(layout.first + i);
    tui_rect scan, more;
    kb_actions(c, layout.page, &scan, &more);
    if (tui_rect_contains(more, col, row))
        s_key_anchor = layout.first + layout.page < s_key_count ? layout.first + layout.page : 0;
    if (tui_rect_contains(scan, col, row)) {
        if (dk_bt_off()) dk_bt_on();
        else dk_keyboard_open(true);
    }
    return true;
}

bool dk_keyboard_swipe(tui_rect c, int col, int row)
{
    return tui_rect_contains(kb_layout(c).nearby, col, row);
}

bool dk_keyboard_key(tui_rect c, ls_tk_t key, char ch)
{
    if (key == LS_TK_WHEEL_DOWN || key == LS_TK_WHEEL_UP) {
        if (key == LS_TK_WHEEL_DOWN && s_nearby_scroll < s_nearby_limit) s_nearby_scroll++;
        if (key == LS_TK_WHEEL_UP && s_nearby_scroll > 0) s_nearby_scroll--;
        return true;
    }
    if (dk_bt_off() && !s_key_count && (key == LS_TK_ENTER || (key == LS_TK_CHAR && (ch == 'b' || ch == 'B')))) { dk_bt_on(); return true; }
    const size_t len = strlen(s_key_test);
    bool ready = false;
    for (int i = 0; i < s_key_count; i++) ready |= s_keys[i].keyboard && s_keys[i].saved && s_keys[i].state == HID_READY;
    if (ready && key == LS_TK_CHAR && ch >= ' ' && ch <= '~') {
        if (len + 1 < sizeof(s_key_test)) s_key_test[len] = ch;
        return true;
    }
    if (ready && key == LS_TK_BACKSPACE) { if (len) s_key_test[len - 1] = 0; return true; }
    if (ready && key == LS_TK_ENTER) { s_key_test[0] = 0; return true; }
    if (key != LS_TK_CHAR) return false;
    if (ch == 's' || ch == 'S') { dk_keyboard_open(true); return true; }
    const kb_layout_t layout = kb_layout(c);
    if ((ch == 'm' || ch == 'M') && layout.page > 0 && s_key_count > layout.page) {
        s_key_anchor = layout.first + layout.page < s_key_count ? layout.first + layout.page : 0;
        return true;
    }
    return ch >= '1' && ch < '1' + layout.count && kb_pair(layout.first + ch - '1');
}

/* The QR uses the same pixel layer as apps and includes its four-module quiet zone. */
enum { PHONE_QR_VERSION = 3, PHONE_QR_SIDE = PHONE_QR_VERSION * 4 + 17 + 8 };

static bool phone_url(char url[40])
{
    return ls_rterm_phone_url && ls_rterm_phone_url(url, 40);
}

static void phone_draw(tui_surface *sf, tui_rect c, tui_rect clip, bool front)
{
    dk_fill(sf, clip, TUI_DEFAULT_ATTR);
    if (!front) return;
    static EXT_RAM_BSS_ATTR uint16_t pixels[PHONE_QR_SIDE * PHONE_QR_SIDE];
    static char last_url[40];
    static unsigned serial;
    char url[40];
    int cw = 0, ch = 0;
    ls_tui_geometry(NULL, NULL, &cw, &ch);
    if (c.w < 34 || c.h < 20 || cw <= 0 || ch <= 0) {
        dk_text(sf, clip, c.x + 1, c.y + 1, "Maximize to show the phone QR.", TUI_DEFAULT_ATTR);
        return;
    }
    if (phone_url(url)) {
        if (strcmp(url, last_url)) {
            uint8_t tmp[qrcodegen_BUFFER_LEN_FOR_VERSION(PHONE_QR_VERSION)];
            uint8_t qr[qrcodegen_BUFFER_LEN_FOR_VERSION(PHONE_QR_VERSION)];
            if (!qrcodegen_encodeText(url, tmp, qr, qrcodegen_Ecc_LOW, PHONE_QR_VERSION,
                                      PHONE_QR_VERSION, qrcodegen_Mask_AUTO, false)) return;
            for (int y = 0; y < PHONE_QR_SIDE; y++)
                for (int x = 0; x < PHONE_QR_SIDE; x++)
                    pixels[y * PHONE_QR_SIDE + x] = qrcodegen_getModule(qr, x - 4, y - 4) ? 0 : 0xffff;
            snprintf(last_url, sizeof(last_url), "%s", url);
            serial++;
        }
        const int h = c.h - 3 < 17 ? c.h - 3 : 17;
        const int square = (h * ch + cw / 2) / cw;
        const int w = square < c.w ? square : c.w;
        const tui_rect box = tui_rect_make(c.x + (c.w - w) / 2, c.y, w, h);
        tui_fill(sf, tui_rect_intersect(clip, box), LS_TUI_IMAGE_CELL, TUI_DEFAULT_ATTR);
        ls_tui_image(box, pixels, PHONE_QR_SIDE, PHONE_QR_SIDE, serial);
        dk_text(sf, clip, c.x + 1, c.y + h, url, dk_well_hue(TUI_CYAN));
        dk_text(sf, clip, c.x + 1, c.y + h + 1, "Same Wi-Fi. Use the LINK password.", TUI_DEFAULT_ATTR);
        return;
    }
    const uint8_t art = TUI_ATTR(TUI_MAGENTA | TUI_BRIGHT, TUI_BLUE);
    const tui_rect well = tui_rect_intersect(clip, tui_rect_make(c.x + 1, c.y + 1, c.w - 2, 5));
    dk_fill(sf, well, art);
    dk_text(sf, well, well.x + 1, well.y + 1, ".---.     (( Wi-Fi ))     .------.", art);
    dk_text(sf, well, well.x + 1, well.y + 2, "| : |  ---------------->  | DESK |", art);
    dk_text(sf, well, well.x + 1, well.y + 3, "'---'                     '------'", art);
    dk_text(sf, clip, c.x + 1, c.y + 7, "Connect both devices to the same Wi-Fi.", TUI_DEFAULT_ATTR);
    dk_text(sf, clip, c.x + 1, c.y + 9, "Turn on Web screen in LINK.", TUI_DEFAULT_ATTR);
    dk_text(sf, clip, c.x + 1, c.y + 10, "Use its password when the phone asks.", TUI_DEFAULT_ATTR);
    kb_button(sf, clip, kb_rect(c, c.h - 3), "OPEN LINK [L]", TUI_CYAN);
}

static bool phone_open_link(void)
{
    char url[40];
    if (phone_url(url)) return false;
    ls_desk_open_app("link");
    return true;
}

/* The buttons of a shell window: one row, bottom right of its client, the
   same size and place as the dialogs' (ls_desk_dialogs.c). */
#define BTN_W 12
static tui_rect btn(tui_rect c, int from_right)
{
    const int h = dk_touch_layout() ? 2 : 1;
    return tui_rect_make(c.x + c.w - 1 - (BTN_W + 1) * (from_right + 1),
                         c.y + c.h - 1 - h, BTN_W, h);
}
static tui_rect ok_rect(tui_rect c) { return btn(c, 0); }

/* A picture's colour on the face, by the face's lightness, made to read. */
static uint8_t hue(uint8_t light, uint8_t dark) { return dk_fit(dk_light_face() ? light : dark, dk_face_bg(), 30); }

/* The About window: a fin cutting a sea of signal, the name, what it is. */
static void about(tui_surface *sf, tui_rect c, tui_rect clip)
{
    const uint8_t fin = hue(TUI_BLUE, TUI_CYAN | TUI_BRIGHT), back = hue(TUI_BLACK, TUI_WHITE | TUI_BRIGHT);
    const uint8_t sea = hue(TUI_BLUE, TUI_BLUE | TUI_BRIGHT), foam = hue(TUI_CYAN, TUI_CYAN);
    const uint8_t tx = dk_attr(R_FACE), st = dk_attr(R_STRONG);
    const int fx = c.x + 9, fy = c.y + 1;
    for (int r = 0; r < 6; r++) {
        ls_box_put(sf, clip, fx - r - 1, fy + r, LS_BOX_DIAG_R, fin);
        ls_box_put(sf, clip, fx + 1 + r / 3, fy + r, LS_BOX_DIAG_L, back);
    }
    /* the sea: braille swell, the signal on it */
    static const uint16_t SWELL[12] = {0x2880, 0x28C0, 0x28E0, 0x28F0, 0x28E0, 0x28C0,
                                       0x2880, 0x2840, 0x2844, 0x2846, 0x2844, 0x2840};
    for (int x = 0; x < 16; x++) {
        ls_braille_put(sf, clip, c.x + 1 + x, fy + 6, (int16_t)SWELL[x % 12], sea);
        tui_put_char(sf, clip, c.x + 1 + x, fy + 7, (x & 3) == 1 ? '~' : ' ', foam);
    }
    const int x = c.x + 20;
    static const char NAME[] = "L A K E S H A R K";
    for (int i = 0; NAME[i]; i++)
        if (NAME[i] != ' ') tui_put_char(sf, clip, x + i, c.y + 1, NAME[i], i < 7 ? fin : back);
    dk_text(sf, clip, x, c.y + 2, "D E S K T O P", hue(TUI_RED, TUI_YELLOW | TUI_BRIGHT));
    dk_text(sf, clip, x, c.y + 4, "Windows 95, in characters, on the board.", tx);
    char line[80];
    snprintf(line, sizeof(line), "Firmware %s", ls_desk_version());
    dk_text(sf, clip, x, c.y + 5, line, tx);
    snprintf(line, sizeof(line), "Scheme: %s", ls_desk_theme_name(ls_desk_theme()));
    dk_text(sf, clip, x, c.y + 6, line, tx);
    int open = 0, apps = 0;
    ls_desk_win_info_t wi;
    for (int z = 0; ls_desk_window_at(z, &wi); z++) { open++; apps += wi.app; }
    snprintf(line, sizeof(line), "%d window%s, %d app%s; one app runs live.",
             open, open == 1 ? "" : "s", apps, apps == 1 ? "" : "s");
    dk_text(sf, clip, x, c.y + 7, line, tx);
    dk_hline(sf, clip, c.x + 2, c.y + 9, c.w - 4, LS_BOX_H, dk_attr(R_SHADOW));
    /* Keys, as a short table. */
    static const char *const K[][2] = {
        {"F10", "menu bar"}, {"F6", "next window"}, {"F11", "full screen"},
        {"F9", "scheme"}, {"F2", "rename icon"}, {"Del", "icon to bin"},
        {"F1", "this window"}, {"Esc", "back, then menu"},
    };
    int ky = c.y + 10, kx = c.x + 3;
    for (unsigned i = 0; i < sizeof(K) / sizeof(K[0]); i++) {
        const int col = kx + (int)(i % 3) * 20, row = ky + (int)(i / 3);
        dk_text(sf, clip, col, row, K[i][0], dk_attr(R_ACCEL));
        dk_text(sf, clip, col + 4, row, K[i][1], st);
    }
    dk_text(sf, clip, kx, ky + 3, "Ctrl+Esc Start   Ctrl+Tab switches windows   Ctrl+F4 closes one", tx);
    dk_pushbtn(sf, clip, ok_rect(c), "OK", DK_BS_DEFAULT | DK_BS_FOCUS);
}

/* ---------------------------------------------------------- Shut Down -- */

enum { SD_LEAVE, SD_CLOSE, SD_PARK, SD_LOCK, SD_N };
static const char *const SD_TEXT[SD_N] = {
    "&Leave the desktop (the board's own screens)",
    "&Close all windows",
    "&Park the receiver",
    "Loc&k the screen",
};
static int s_sd_choice;
static int s_sd_focus;                  /* 0 the choices, 1 Yes, 2 No: Tab walks them */

static tui_rect sd_row(tui_rect c, int i) { return tui_rect_make(c.x + 16, c.y + 3 + i, c.w - 18, 1); }
static tui_rect sd_yes(tui_rect c) { return btn(c, 1); }
static tui_rect sd_no(tui_rect c) { return btn(c, 0); }

/* A monitor with the power mark on its screen, the dialog's picture. */
static void sd_art(tui_surface *sf, tui_rect clip, int x, int y)
{
    const uint8_t hi = dk_attr(R_HILITE), lo = dk_attr(R_SHADOW);
    ls_box_put(sf, clip, x, y, LS_BOX_ARC_DR, hi);
    dk_hline(sf, clip, x + 1, y, 9, LS_BOX_H, hi);
    ls_box_put(sf, clip, x + 10, y, LS_BOX_ARC_DL, lo);
    for (int r = 1; r <= 4; r++) {
        ls_box_put(sf, clip, x, y + r, LS_BOX_V, hi);
        ls_box_put(sf, clip, x + 10, y + r, LS_BOX_V, lo);
    }
    ls_box_put(sf, clip, x, y + 5, LS_BOX_ARC_UR, hi);
    dk_hline(sf, clip, x + 1, y + 5, 9, LS_BOX_H, lo);
    ls_box_put(sf, clip, x + 10, y + 5, LS_BOX_ARC_UL, lo);
    const uint8_t screen = TUI_ATTR(TUI_RED | TUI_BRIGHT, TUI_BLUE);
    dk_fill(sf, tui_rect_intersect(clip, tui_rect_make(x + 1, y + 1, 9, 4)), TUI_ATTR(TUI_WHITE, TUI_BLUE));
    /* the power mark: a broken ring and its stroke */
    ls_box_put(sf, clip, x + 5, y + 1, LS_BOX_V, screen);
    ls_box_put(sf, clip, x + 5, y + 2, LS_BOX_V, screen);
    ls_box_put(sf, clip, x + 3, y + 2, LS_BOX_ARC_DR, screen);
    ls_box_put(sf, clip, x + 7, y + 2, LS_BOX_ARC_DL, screen);
    ls_box_put(sf, clip, x + 3, y + 3, LS_BOX_ARC_UR, screen);
    dk_hline(sf, clip, x + 4, y + 3, 3, LS_BOX_H, screen);
    ls_box_put(sf, clip, x + 7, y + 3, LS_BOX_ARC_UL, screen);
    dk_hline(sf, clip, x + 3, y + 6, 5, LS_BOX_H, lo);
}

static void shutdown(tui_surface *sf, tui_rect c, tui_rect clip)
{
    sd_art(sf, clip, c.x + 2, c.y + 1);
    dk_text(sf, clip, c.x + 16, c.y + 1, "Are you sure you want to:", dk_attr(R_STRONG));
    for (int i = 0; i < SD_N; i++) {
        const tui_rect r = sd_row(c, i);
        const bool on = s_sd_choice == i, lit = on && s_sd_focus == 0;
        if (lit) dk_fill(sf, tui_rect_intersect(clip, tui_rect_make(r.x + 3, r.y, dk_label_len(SD_TEXT[i]) + 2, 1)), dk_attr(R_SELECT));
        else if (dk_hover(r)) dk_fill(sf, tui_rect_intersect(clip, tui_rect_make(r.x + 3, r.y, dk_label_len(SD_TEXT[i]) + 2, 1)), dk_attr(R_TASKHOVER));
        dk_radio(sf, clip, r.x, r.y, on, NULL);
        dk_label(sf, clip, r.x + 4, r.y, SD_TEXT[i], lit ? dk_attr(R_SELECT) : dk_hover(r) ? dk_attr(R_TASKHOVER) : dk_attr(R_FACE), !lit && !dk_hover(r));
    }
    /* Enter presses the button with the ring; with the ring on the choices, Yes */
    dk_pushbtn(sf, clip, sd_yes(c), "&Yes", (s_sd_focus != 2 ? DK_BS_DEFAULT : 0) | (s_sd_focus == 1 ? DK_BS_FOCUS : 0));
    dk_pushbtn(sf, clip, sd_no(c), "&No", (s_sd_focus == 2 ? DK_BS_DEFAULT | DK_BS_FOCUS : 0));
}

int dk_open_shutdown(void)
{
    s_sd_choice = SD_LEAVE;
    s_sd_focus = 0;
    dk_anim_dim();
    return dk_open_shell(DK_SHELL_SHUTDOWN, "Shut Down LakeShark Desktop", 70, 10);
}

static void sd_yes_do(dk_win_t *w)
{
    const int choice = s_sd_choice;
    ls_desk_close(w->id);
    switch (choice) {
    case SD_LEAVE: dk_do(A_DESK_OFF, 0); break;
    case SD_CLOSE: dk_do(A_CLOSE_ALL, 0); break;
    case SD_PARK: dk_do(A_PARK, 0); break;
    case SD_LOCK: dk_do(A_LOCK, 0); break;
    default: break;
    }
}

/* ------------------------------------------------------------- common -- */

void dk_shell_draw(tui_surface *sf, dk_win_t *w, tui_rect client, tui_rect clip, bool front)
{
    (void)front;
    if (w->shell == DK_SHELL_ABOUT) about(sf, client, clip);
    else if (w->shell == DK_SHELL_DISPLAY) dk_props_draw(sf, client, clip);
    else if (w->shell == DK_SHELL_SHUTDOWN) shutdown(sf, client, clip);
    else if (w->shell == DK_SHELL_STUDIO) dk_studio_draw(sf, client, clip);
    else if (w->shell == DK_SHELL_HOME) dk_home_draw(sf, client, clip);
    else if (w->shell == DK_SHELL_CPL) dk_cpl_draw(sf, client, clip);
    else if (w->shell == DK_SHELL_KEYBOARD) dk_keyboard_draw(sf, client, clip);
    else if (w->shell == DK_SHELL_PHONE) phone_draw(sf, client, clip, front);
    else dk_dialogs_draw(sf, w, client, clip);
}

bool dk_shell_tap(dk_win_t *w, tui_rect c, int col, int row)
{
    if (w->shell == DK_SHELL_DISPLAY) return dk_props_tap(c, col, row);
    if (w->shell == DK_SHELL_STUDIO) return dk_studio_tap(w, c, col, row);
    if (w->shell == DK_SHELL_HOME) return dk_home_tap(w, c, col, row);
    if (w->shell == DK_SHELL_CPL) return dk_cpl_tap(w, c, col, row);
    if (w->shell == DK_SHELL_KEYBOARD) return dk_keyboard_tap(c, col, row);
    if (w->shell == DK_SHELL_PHONE) return tui_rect_contains(kb_rect(c, c.h - 3), col, row) && phone_open_link();
    if (w->shell >= DK_SHELL_PROMPT && w->shell != DK_SHELL_CPL) return dk_dialogs_tap(w, c, col, row);
    if (w->shell == DK_SHELL_SHUTDOWN) {
        for (int i = 0; i < SD_N; i++)
            if (tui_rect_contains(sd_row(c, i), col, row)) {
                s_sd_choice = i;
                s_sd_focus = 0;
                if (dk_click_double()) sd_yes_do(w);
                return true;
            }
        if (tui_rect_contains(sd_yes(c), col, row)) { sd_yes_do(w); return true; }
        if (tui_rect_contains(sd_no(c), col, row)) { ls_desk_close(w->id); return true; }
        return false;
    }
    if (tui_rect_contains(ok_rect(c), col, row)) { ls_desk_close(w->id); return true; }
    return false;
}

bool dk_shell_key(dk_win_t *w, ls_tk_t k, char ch)
{
    if (w->shell == DK_SHELL_DISPLAY) return dk_props_key(k, ch);
    if (w->shell == DK_SHELL_STUDIO) return dk_studio_key(w, k, ch);
    if (w->shell == DK_SHELL_HOME) return dk_home_key(w, k, ch);
    if (w->shell == DK_SHELL_CPL) return dk_cpl_key(w, k, ch);
    if (w->shell == DK_SHELL_PHONE) {
        if (k == LS_TK_ESC) { ls_desk_close(w->id); return true; }
        return k == LS_TK_CHAR && (ch == 'l' || ch == 'L') && phone_open_link();
    }
    if (w->shell == DK_SHELL_KEYBOARD) {
        if (k == LS_TK_ESC) { ls_desk_close(w->id); return true; }
        tui_rect c;
        dk_win_rects(w, NULL, &c);
        return dk_keyboard_key(c, k, ch);
    }
    if (w->shell >= DK_SHELL_PROMPT && w->shell != DK_SHELL_CPL) return dk_dialogs_key(w, k, ch);
    if (w->shell == DK_SHELL_SHUTDOWN) {
        if (k == LS_TK_UP) { s_sd_choice = (s_sd_choice + SD_N - 1) % SD_N; s_sd_focus = 0; return true; }
        if (k == LS_TK_DOWN) { s_sd_choice = (s_sd_choice + 1) % SD_N; s_sd_focus = 0; return true; }
        if (k == LS_TK_TAB) { s_sd_focus = (s_sd_focus + ((dk_mods() & LS_IMOD_SHIFT) ? 2 : 1)) % 3; return true; }
        if (k == LS_TK_LEFT || k == LS_TK_RIGHT) { s_sd_focus = s_sd_focus == 1 ? 2 : 1; return true; }
        if (k == LS_TK_ENTER || (k == LS_TK_CHAR && ch == ' ' && s_sd_focus)) {
            if (s_sd_focus == 2) ls_desk_close(w->id);
            else sd_yes_do(w);
            return true;
        }
        if (k == LS_TK_ESC) { ls_desk_close(w->id); return true; }
        if (k == LS_TK_CHAR) {                        /* a marked letter, with Alt or alone */
            const char up = (char)(ch >= 'a' && ch <= 'z' ? ch - 32 : ch);
            if (up == 'Y') { sd_yes_do(w); return true; }
            if (up == 'N') { ls_desk_close(w->id); return true; }
            for (int i = 0; i < SD_N; i++) if (dk_label_key(SD_TEXT[i]) == up) { s_sd_choice = i; s_sd_focus = 0; }
        }
        return true;                                  /* modal: nothing else */
    }
    if (k == LS_TK_ENTER || k == LS_TK_ESC || (k == LS_TK_CHAR && ch == ' ')) { ls_desk_close(w->id); return true; }
    return false;
}
