/* BOARD GAMEPAD: the board as a Bluetooth keyboard, mouse or gamepad. The
   screen shows the link (the board, the air, the host), the device being
   played in large ASCII with the keys held right now lit, where the reports
   have moved the host's pointer or stick, and how many reports a second
   went out. Every moving part follows a held key or a sent report. */
#include <lakeshark_app.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
static int device, kind = LAP_HID_GAMEPAD, result;
static bool supported;
static uint32_t sent_at;
static unsigned reports, events;
static uint8_t report_map[128];
static int map_size;
static lap_ble_peripheral_status_t status;
/* what the reports did: the pointer's travel, the last stick, spaces typed */
static int mouse_x, mouse_y, pad_x, pad_y;
static unsigned spaces;
static bool space_was;
/* reports a second, the last 96 seconds */
#define RATE 96
static uint16_t rate[RATE];
static unsigned rate_n, this_sec;
static uint32_t sec_at;
static uint32_t ok_at;              /* the last report the host took */

static int W, H;
#define A(fg) LAP_ATTR((fg), LAP_BLACK)
#define FAINT A(LAP_BLACK | LAP_BRIGHT)
static void put(int x, int y, uint8_t a, const char *fmt, ...) {
    if (y < 0 || y >= H || x < 0 || x >= W) return;
    char b[100];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof(b), fmt, ap);
    va_end(ap);
    if ((int)strlen(b) > W - x) b[W - x] = 0;
    lap_put_str(x, y, b, a);
}
static void cell(int x, int y, int16_t ch, uint8_t a) {
    if (x >= 0 && x < W && y >= 0 && y < H) lap_put_cell(x, y, ch, a);
}

static void enter(void) {
    lap_caps_t caps;
    lap_caps(&caps, sizeof(caps));
    supported = (caps.hardware & LAP_HW_HID_DEVICE) != 0;
    reports = events = 0;
    device = 0;
    sent_at = 0;
    mouse_x = mouse_y = pad_x = pad_y = 0;
    spaces = 0;
    space_was = false;
    rate_n = this_sec = 0;
    sec_at = lap_millis();
    ok_at = 0;
    if (supported) {
        map_size = lap_hid_device_report_map(kind, report_map, sizeof(report_map));
        device = lap_hid_device_open(kind, "LakeShark Controller");
    }
}
static void leave(void) {
    if (device > 0)
        lap_hid_device_close(device);
    device = 0;
}
static bool key(lap_key_t k, char ch) {
    if (k != LAP_KEY_CHAR)
        return false;
    /* Switch after close acknowledgement (A opens; 1/2/3 select). */
    if (ch >= '1' && ch <= '3') {
        leave();
        kind = ch - '0';
        return true;
    }
    if (ch == 'a' && device <= 0) {
        enter();
        return true;
    }
    if (ch == 's') {
        leave();
        return true;
    }
    return false;
}

/* ---- pictures ------------------------------------------------------------ */
static void art(int x, int y, const char *const *rows, int n, uint8_t a) {
    for (int r = 0; r < n; r++)
        for (int c = 0; rows[r][c]; c++)
            if (rows[r][c] != ' ') cell(x + c, y + r, rows[r][c], a);
}
/* The board, the air between, the host. The air carries one mark a report:
   each report sent moves it a step. 7 rows. */
static int link(int y) {
    static const char *const board[5] = {".-------.", "|[=====]|", "|[ LS  ]|", "| o o o |", "'-------'"};
    static const char *const host[5] = {" .-------. ", " |  ___  | ", " | |   | | ", " '-------' ", "/_________\\"};
    const int x = (W - 50) / 2 > 0 ? (W - 50) / 2 : 0;
    const bool open = device > 0, up = open && status.connected, enc = up && status.encrypted;
    art(x, y, board, 5, A(open ? LAP_CYAN | LAP_BRIGHT : LAP_CYAN));
    art(x + 39, y, host, 5, up ? A(LAP_WHITE | LAP_BRIGHT) : FAINT);
    put(x + 1, y + 5, A(LAP_CYAN), "THIS BOARD");
    put(x + 42, y + 5, up ? A(LAP_WHITE) : FAINT, "HOST");
    /* the air: dotted when listening, a line when joined, a lock when encrypted */
    const int ax = x + 11, aw = 26, ay = y + 2;
    for (int c = 0; c < aw; c++) {
        int16_t ch = !open ? ' ' : !up ? (c % 3 ? ' ' : ')') : '-';
        cell(ax + c, ay, ch, up ? A(enc ? LAP_GREEN : LAP_YELLOW) : A(LAP_BLUE | LAP_BRIGHT));
    }
    if (up) {
        const int p = (int)(reports % (unsigned)aw);
        cell(ax + p, ay, '>', A(LAP_GREEN | LAP_BRIGHT));
    }
    const char *what = !supported ? "no HID on this firmware" : !open ? "closed: A opens" : !up ? "advertising: pair on the host"
                       : enc ? "joined, encrypted" : "joined, not encrypted";
    const uint8_t wh = !supported || !open ? A(LAP_RED | LAP_BRIGHT) : !up ? A(LAP_YELLOW | LAP_BRIGHT) : enc ? A(LAP_GREEN | LAP_BRIGHT) : A(LAP_YELLOW | LAP_BRIGHT);
    put(ax + (aw - (int)strlen(what)) / 2 > ax ? ax + (aw - (int)strlen(what)) / 2 : ax, ay - 1, wh, "%s", what);
    if (up) put(ax + 6, ay + 1, A(enc ? LAP_GREEN : LAP_YELLOW), enc ? "[#] locked" : "[ ] open");
    return 7;
}
/* the three kinds as chips, the one in use filled */
static int chips(int y) {
    static const char *const names[3] = {"1 KEYBOARD", "2 MOUSE", "3 GAMEPAD"};
    int x = (W - 38) / 2 > 0 ? (W - 38) / 2 : 0;
    for (int i = 0; i < 3; i++) {
        const bool on = kind == i + 1;
        put(x, y, on ? LAP_ATTR(LAP_BLACK, LAP_CYAN | LAP_BRIGHT) : A(LAP_CYAN), " %s ", names[i]);
        x += (int)strlen(names[i]) + 3;
    }
    return 1;
}
static void lit(int x, int y, const char *t, bool on, uint8_t hue) {
    put(x, y, on ? LAP_ATTR(LAP_BLACK, hue | LAP_BRIGHT) : A(hue), "%s", t);
}
/* The device in play, its keys lit while held. 9 rows. */
static int device_art(int y, bool l, bool r, bool u, bool d, bool f) {
    const int x = (W - 46) / 2 > 0 ? (W - 46) / 2 : 0;
    if (kind == LAP_HID_KEYBOARD) {
        static const char *const kb[9] = {
            ".--------------------------------------------.",
            "| ` 1 2 3 4 5 6 7 8 9 0 - = .--. .-.-.-.     |",
            "| q w e r t y u i o p [ ] \\ |  | | | | |     |",
            "| a s d f g h j k l ; ' .-. '--' '-'-'-'     |",
            "| z x c v b n m , . / .   |                  |",
            "|                                            |",
            "'--------------------------------------------'",
            "", ""};
        art(x, y, kb, 7, A(LAP_WHITE));
        lit(x + 6, y + 5, "[         SPACE         ]", f, LAP_GREEN);
        put(x + 34, y + 4, A(LAP_WHITE), "only SPACE");
        put(x + 34, y + 5, A(LAP_WHITE), "is sent");
        put(x, y + 7, A(LAP_GREEN), "SPACES SENT %u", spaces);
        return 8;
    }
    if (kind == LAP_HID_MOUSE) {
        static const char *const ms[8] = {"   .-----.   ", "  /   |   \\  ", " |    |    | ", " |----+----| ", " |         | ",
                                          " |         | ", "  \\       /  ", "   '-----'   "};
        art(x + 1, y, ms, 8, A(LAP_WHITE));
        lit(x + 4, y + 1, "L", f, LAP_GREEN);
        lit(x + 8, y + 1, "R", false, LAP_GREEN);
        /* the arrows, as the board's keys */
        lit(x + 20, y + 2, " ^ ", u, LAP_CYAN);
        lit(x + 16, y + 3, " < ", l, LAP_CYAN);
        lit(x + 24, y + 3, " > ", r, LAP_CYAN);
        lit(x + 20, y + 4, " v ", d, LAP_CYAN);
        /* where the reports have moved the host's pointer, wrapped on a small screen */
        const int px = x + 31, py = y, pw = 15, ph = 7;
        put(px, py, FAINT, ".-------------.");
        for (int rr = 1; rr < ph - 1; rr++) { cell(px, py + rr, '|', FAINT); cell(px + pw - 1, py + rr, '|', FAINT); for (int c = 1; c < pw - 1; c++) cell(px + c, py + rr, (rr + c) % 4 ? ' ' : '.', FAINT); }
        put(px, py + ph - 1, FAINT, "'-------------'");
        int cx = mouse_x / 16 % (pw - 2), cy = mouse_y / 32 % (ph - 2);
        if (cx < 0) cx += pw - 2;
        if (cy < 0) cy += ph - 2;
        cell(px + 1 + cx, py + 1 + cy, '^', A(LAP_YELLOW | LAP_BRIGHT));
        put(px, py + ph, A(LAP_YELLOW), "moved %+d,%+d", mouse_x, mouse_y);
        return 9;
    }
    static const char *const gp[8] = {
        "    .-----.                      .-----.    ",
        "  .'       '--------------------'       '.  ",
        " /                                        \\ ",
        "|                                          |",
        "|                                          |",
        " \\           .----------------.           / ",
        "  '---------'                  '---------'  ", ""};
    art(x + 1, y, gp, 7, A(LAP_WHITE));
    lit(x + 9, y + 2, " ^ ", u, LAP_CYAN);
    lit(x + 5, y + 3, " < ", l, LAP_CYAN);
    lit(x + 13, y + 3, " > ", r, LAP_CYAN);
    lit(x + 9, y + 4, " v ", d, LAP_CYAN);
    lit(x + 32, y + 3, "( 1 )", f, LAP_GREEN);
    /* the stick the host sees, from the last report */
    const int sx = x + 20, sy = y + 2;
    put(sx, sy, FAINT, ".-----.");
    put(sx, sy + 1, FAINT, "|  +  |");
    put(sx, sy + 2, FAINT, "'-----'");
    const int ox = pad_x > 0 ? 2 : pad_x < 0 ? -2 : 0, oy = pad_y > 0 ? 1 : pad_y < 0 ? -1 : 0;
    cell(sx + 3 + ox, sy + 1 + oy, 'O', A(pad_x || pad_y ? LAP_YELLOW | LAP_BRIGHT : LAP_YELLOW));
    put(x, y + 7, A(LAP_YELLOW), "STICK %+4d,%+4d  BUTTON 1 %s", pad_x, pad_y, f ? "down" : "up");
    return 8;
}
/* The report the keys make right now, byte by byte under what each byte
   means; bright while reports are going out, faint while nothing is sent. */
static uint8_t cur[8];
static size_t cur_n;
static int report_strip(int y) {
    static const char *const kb[8] = {"mod", "-", "key", "key", "key", "key", "key", "key"};
    static const char *const ms[4] = {"btn", "dx", "dy", "whl"};
    static const char *const gp[6] = {"btn", "-", "X", "Y", "-", "-"};
    const char *const *names = kind == LAP_HID_KEYBOARD ? kb : kind == LAP_HID_MOUSE ? ms : gp;
    const bool live = ok_at && lap_millis() - ok_at < 250;
    put(0, y, A(LAP_GREEN | LAP_BRIGHT), "REPORT");
    put(7, y, live ? A(LAP_GREEN) : FAINT, live ? "%u bytes going out" : "%u bytes, not going out", (unsigned)cur_n);
    for (size_t i = 0; i < cur_n; i++) {
        const int x = 2 + (int)i * 6;
        put(x, y + 1, FAINT, "%s", names[i]);
        put(x, y + 2, cur[i] ? (live ? LAP_ATTR(LAP_BLACK, LAP_GREEN | LAP_BRIGHT) : A(LAP_GREEN)) : (live ? A(LAP_WHITE) : FAINT), " %02x ", cur[i]);
    }
    return 3;
}
/* The descriptor the host is given, as hex: each item's prefix coloured by
   its kind (main magenta, global cyan, local yellow), its data dim. */
static int descriptor(int y, int rows) {
    put(0, y, A(LAP_MAGENTA | LAP_BRIGHT), "DESCRIPTOR");
    if (map_size <= 0) { put(11, y, FAINT, "not read"); return 1; }
    int items = 0, inputs = 0;
    const int per = W >= 50 ? 16 : 12;
    int i = 0;
    while (i < map_size && i < (int)sizeof(report_map)) {
        const uint8_t p = report_map[i];
        const int n = (p & 3) == 3 ? 4 : p & 3, t = p & 0x0C;
        const uint8_t hue = t == 0 ? LAP_MAGENTA | LAP_BRIGHT : t == 4 ? LAP_CYAN | LAP_BRIGHT : LAP_YELLOW | LAP_BRIGHT;
        items++;
        if ((p & 0xFC) == 0x80) inputs++;
        for (int k = 0; k <= n && i + k < map_size; k++) {
            const int at = i + k, r = at / per, c = at % per;
            if (r >= rows) break;
            put(2 + c * 3, y + 1 + r, k ? A(LAP_WHITE) : A(hue), "%02x", report_map[at]);
        }
        i += n + 1;
    }
    put(11, y, A(LAP_WHITE), "%d bytes, %d items, %d input%s", map_size, items, inputs, inputs == 1 ? "" : "s");
    const int used = (map_size + per - 1) / per;
    return 1 + (used < rows ? used : rows);
}
/* reports a second, braille, newest at the right */
static int rate_graph(int y, int h) {
    const int w = W - 10 > 40 ? 40 : W - 10;
    put(0, y, A(LAP_MAGENTA | LAP_BRIGHT), "REPORTS/S");
    unsigned hi = 25;
    for (unsigned i = 0; i < rate_n; i++) if (rate[i] > hi) hi = rate[i];
    static const uint8_t bit[2][4] = {{0x40, 0x04, 0x02, 0x01}, {0x80, 0x20, 0x10, 0x08}};   /* bottom up */
    for (int c = 0; c < w; c++) {
        for (int r = 0; r < h; r++) cell(10 + c, y + r, r == h - 1 ? (c % 2 ? '.' : ':') : (r % 2 == 1 && c % 5 == 0) ? '.' : ' ', FAINT);
    }
    const int first = (int)rate_n > w * 2 ? (int)rate_n - w * 2 : 0;
    for (int i = first; i < (int)rate_n; i++) {
        const int col = w * 2 - ((int)rate_n - i), lvl = (int)(rate[i] * (unsigned)(h * 4) / hi);
        uint8_t m[16] = {0};
        for (int k = 0; k < lvl && k < h * 4; k++) m[h - 1 - k / 4] |= bit[col & 1][k & 3];
        for (int r = 0; r < h; r++) if (m[r]) cell(10 + col / 2, y + r, LAP_BRAILLE(m[r]), A(LAP_MAGENTA | LAP_BRIGHT));
    }
    put(0, y + 1, A(LAP_WHITE | LAP_BRIGHT), "%4u now", rate_n ? rate[rate_n - 1] : 0);
    put(0, y + 2, FAINT, "%u max", hi);
    put(10, y + h, FAINT, "-%ds", w * 2);
    put(10 + w - 3, y + h, FAINT, "now");
    return h;
}

static void draw(void) {
    W = lap_cols();
    H = lap_rows();
    const bool left = lap_key_down(LAP_KEY_LEFT), right = lap_key_down(LAP_KEY_RIGHT);
    const bool up = lap_key_down(LAP_KEY_UP), down = lap_key_down(LAP_KEY_DOWN);
    const bool fire = lap_key_down(128 + ' ');
    /* Held input sends release reports too. Keyboard sends space; mouse
       uses arrow movement; gamepad axes follow arrows and space=button1. */
    uint8_t *report = cur;
    memset(cur, 0, sizeof(cur));
    cur_n = kind == 1 ? 8 : kind == 2 ? 4 : 6;
    if (kind == LAP_HID_KEYBOARD) {
        if (fire)
            report[2] = 0x2c;
    } else if (kind == LAP_HID_MOUSE) {
        report[0] = fire;
        report[1] = (right - left) * 4;
        report[2] = (down - up) * 4;
    } else {
        report[0] = fire;
        report[2] = (right - left) * 100;
        report[3] = (down - up) * 100;
    }
    if (device > 0) {
        lap_ble_peripheral_status(device, &status);
        lap_gatt_server_event_t e;
        uint8_t payload[128];
        for (int i = 0; i < 8 && lap_gatt_server_next(device, &e, payload, sizeof(payload)) == 1;
             i++)
            events++;
        if (status.connected && lap_millis() - sent_at >= 40) {
            const size_t n = cur_n;
            result = lap_hid_device_send(device, report, n);
            if (!result) {
                ok_at = lap_millis();
                reports++;
                this_sec++;
                if (kind == LAP_HID_MOUSE) { mouse_x += (int8_t)report[1]; mouse_y += (int8_t)report[2]; }
                if (kind == LAP_HID_GAMEPAD) { pad_x = (int8_t)report[2]; pad_y = (int8_t)report[3]; }
                if (kind == LAP_HID_KEYBOARD && fire && !space_was) spaces++;
                space_was = kind == LAP_HID_KEYBOARD && fire;
            }
            sent_at = lap_millis();
        }
    } else
        memset(&status, 0, sizeof(status));
    for (uint32_t now = lap_millis(); now - sec_at >= 1000; sec_at += 1000) {
        if (rate_n == RATE) { memmove(rate, rate + 1, sizeof(rate) - sizeof(rate[0])); rate_n--; }
        rate[rate_n++] = (uint16_t)this_sec;
        this_sec = 0;
        if (now - sec_at > 60000) sec_at = now - 1000;
    }
    char text[100];
    snprintf(text, sizeof(text), "Board HID %s type %d handle %d map %d bytes",
             supported ? "available" : "unsupported", kind, device, map_size);
    lap_put_str(0, 0, text, LAP_ATTR(LAP_CYAN, LAP_BLACK));
    snprintf(text, sizeof(text), "Connected %u encrypted %u reports %u events %u result %d",
             status.connected, status.encrypted, reports, events, result);
    lap_put_str(0, 2, text, LAP_ATTR(LAP_WHITE, LAP_BLACK));
    lap_put_str(0, 4, "1 keyboard / 2 mouse / 3 gamepad; A open; S stop",
                LAP_ATTR(LAP_WHITE, LAP_BLACK));
    lap_put_str(0, 5, "Pair on PC/phone. Arrows move; space button. Release clears.",
                LAP_ATTR(LAP_WHITE, LAP_BLACK));
    int y = 7;
    y += link(y) + 1;
    y += chips(y) + 1;
    y += device_art(y, left, right, up, down, fire) + 1;
    if (!status.connected && (left || right || up || down || fire))
        put(0, y - 1, A(LAP_YELLOW | LAP_BRIGHT), "held, but nothing is sent until a host joins");
    y += report_strip(y) + 1;
    y += descriptor(y, 6) + 1;
    const int gh = H - y - 2;
    rate_graph(y, gh > 16 ? 16 : gh < 3 ? 3 : gh);
}
LAP_ICON_PX("........cccc........", ".......c....c.......", "........cccc........", "....................",
            "....................", "....................", "..fffffffffffffffff.", "..7777777777777777..",
            "..777f777777779777..", ".77fffff7777c777a77.", ".7777f77777777b7777.", ".777777777777777777.",
            ".777777......777777.", ".77777........77777.", ".7777..........7777.", "...7............7...",
            "....................", "....................");

LAP_APP(.id = "board_gamepad", .name = "BOARD GAMEPAD", .sub = "BLE keyboard/mouse/gamepad",
        .version = "1.0.1", .author = "LakeShark", .flags = LAP_CAP_RADIO_TX | LAP_CAP_HID_DEVICE,
        .color = LAP_CYAN, .enter = enter, .leave = leave, .draw = draw, .key = key);
