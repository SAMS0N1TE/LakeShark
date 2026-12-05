/* BOARD GAMEPAD: the board as a Bluetooth keyboard, mouse or gamepad. The
   screen shows the link (the board, the air, the host), the device being
   played in large ASCII with the keys held right now lit, where the reports
   have moved the host's pointer or stick, and how many reports a second
   went out. Every moving part follows a held key or a sent report. */
#include <lakeshark_app.h>
#include <lakeshark_ui.h>
#include <lap3d.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
static int device, kind = LAP_HID_GAMEPAD, result;
static bool supported;
static bool view_ascii;               /* VIEW: the ASCII picture instead of 3D */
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
    result = 0;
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
/* A new kind closes the device and opens the new one: the host sees a
   different descriptor, so it pairs again. */
static void set_kind(int k) {
    if (k < 1 || k > 3) return;
    const bool was_open = device > 0;
    leave();
    kind = k;
    if (was_open) enter();
    else map_size = supported ? lap_hid_device_report_map(kind, report_map, sizeof(report_map)) : 0;
}
static bool key(lap_key_t k, char ch) {
    if (k != LAP_KEY_CHAR)
        return false;
    if (ch >= '1' && ch <= '3') {
        set_kind(ch - '0');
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
    if (ch == 't') {
        set_kind(kind % 3 + 1);
        return true;
    }
    if (ch == 'v') {
        view_ascii = !view_ascii;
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
    /* why the reports are not going out, in words, under the link */
    if (up && result) {
        char why[56];
        if (result == LAP_IO_EAGAIN) snprintf(why, sizeof(why), "joined, the host is not reading reports yet");
        else if (result == LAP_IO_EAUTH) snprintf(why, sizeof(why), "not sent: accept the pairing on the host");
        else snprintf(why, sizeof(why), "not sent: the board refused (%d)", result);
        const int n = (int)strlen(why), wx = (W - n) / 2 > 0 ? (W - n) / 2 : 0;
        put(wx, y + 6, A(LAP_YELLOW | LAP_BRIGHT), "%s", why);
    }
    return 7;
}
/* the three kinds as chips, the one in use filled */
static int chip_y = -1, chip_x[4];
static int chips(int y) {
    static const char *const names[3] = {"1 KEYBOARD", "2 MOUSE", "3 GAMEPAD"};
    int x = (W - 38) / 2 > 0 ? (W - 38) / 2 : 0;
    chip_y = y;
    for (int i = 0; i < 3; i++) {
        const bool on = kind == i + 1;
        chip_x[i] = x;
        put(x, y, on ? LAP_ATTR(LAP_BLACK, LAP_CYAN | LAP_BRIGHT) : A(LAP_CYAN), " %s ", names[i]);
        x += (int)strlen(names[i]) + 3;
    }
    chip_x[3] = x;
    return 1;
}

/* ---- the touch controller -------------------------------------------------
   What a finger on the glass presses while it is held: a D-pad and button 1
   for the gamepad, a trackpad and a click for the mouse, one wide SPACE for
   the keyboard. The pad follows lap_touch() every frame, so holding works;
   taps on it are not commands. */
static int pad_y0 = -1, pad_h, pad_split;
static bool t_l, t_r, t_u, t_d, t_f;
static int t_lastx, t_lasty;
static bool t_tracking;
static int acc_x, acc_y;              /* trackpad motion not yet sent */
static void pad_read(void) {
    t_l = t_r = t_u = t_d = t_f = false;
    lap_touch_t t;
    int cw = 1, chh = 1;
    lap_cell_px(&cw, &chh);
    if (cw < 1) cw = 1;
    if (chh < 1) chh = 1;
    if (pad_y0 < 0 || !lap_touch(&t) || !t.down) { t_tracking = false; return; }
    const int col = t.x / cw, row = t.y / chh;
    if (row < pad_y0 || row >= pad_y0 + pad_h) { t_tracking = false; return; }
    if (kind == LAP_HID_KEYBOARD) { t_f = true; return; }
    if (col >= pad_split) { t_f = true; t_tracking = false; return; }
    if (kind == LAP_HID_MOUSE) {
        if (t_tracking) { acc_x += t.x - t_lastx; acc_y += t.y - t_lasty; }
        t_lastx = t.x; t_lasty = t.y; t_tracking = true;
        return;
    }
    /* the D-pad: which ninth of the pad the finger is in */
    const int cx = col * 3 / (pad_split > 0 ? pad_split : 1), cy = (row - pad_y0) * 3 / (pad_h > 0 ? pad_h : 1);
    t_l = cx == 0; t_r = cx == 2; t_u = cy == 0; t_d = cy == 2;
}
static void box(int x, int y, int w, int h, uint8_t a) {
    for (int c = 1; c < w - 1; c++) { cell(x + c, y, '-', a); cell(x + c, y + h - 1, '-', a); }
    for (int r = 1; r < h - 1; r++) { cell(x, y + r, '|', a); cell(x + w - 1, y + r, '|', a); }
    cell(x, y, '.', a); cell(x + w - 1, y, '.', a); cell(x, y + h - 1, '\'', a); cell(x + w - 1, y + h - 1, '\'', a);
}
static void mid(int x, int y, int w, uint8_t a, const char *t) { put(x + (w - (int)strlen(t)) / 2, y, a, "%s", t); }
static int pad_draw(int y, int h, bool l, bool r, bool u, bool d, bool f) {
    pad_y0 = y; pad_h = h;
    const uint8_t on = LAP_ATTR(LAP_BLACK, LAP_CYAN | LAP_BRIGHT), go = LAP_ATTR(LAP_BLACK, LAP_GREEN | LAP_BRIGHT);
    if (kind == LAP_HID_KEYBOARD) {
        pad_split = W;
        for (int rr = 1; rr < h - 1; rr++) for (int c = 1; c < W - 1; c++) cell(c, y + rr, ' ', f ? go : A(LAP_GREEN));
        box(0, y, W, h, A(f ? LAP_GREEN | LAP_BRIGHT : LAP_GREEN));
        mid(0, y + h / 2, W, f ? go : A(LAP_GREEN | LAP_BRIGHT), "S P A C E");
        mid(0, y + h / 2 + 1, W, f ? go : FAINT, "hold to press");
        return h;
    }
    pad_split = W * 3 / 5;
    if (kind == LAP_HID_MOUSE) {
        box(0, y, pad_split - 1, h, A(t_tracking ? LAP_CYAN | LAP_BRIGHT : LAP_CYAN));
        for (int rr = 1; rr < h - 1; rr++) for (int c = 2; c < pad_split - 2; c += 4) cell(c, y + rr, '.', FAINT);
        mid(0, y + h / 2, pad_split - 1, A(LAP_CYAN | LAP_BRIGHT), t_tracking ? "tracking" : "TRACKPAD: drag");
    } else {
        /* the D-pad as three by three keys, the corners blank */
        const int kw = (pad_split - 1) / 3, kh = h / 3;
        static const char *const arrow[3][3] = {{"", "^", ""}, {"<", "", ">"}, {"", "v", ""}};
        const bool lit3[3][3] = {{false, u, false}, {l, false, r}, {false, d, false}};
        for (int ry = 0; ry < 3; ry++)
            for (int cx = 0; cx < 3; cx++) {
                if (!arrow[ry][cx][0]) continue;
                const int bx = cx * kw, by = y + ry * kh;
                const bool lit = lit3[ry][cx];
                for (int rr = 1; rr < kh - 1; rr++) for (int c = 1; c < kw - 1; c++) cell(bx + c, by + rr, ' ', lit ? on : A(LAP_CYAN));
                box(bx, by, kw, kh, A(lit ? LAP_CYAN | LAP_BRIGHT : LAP_CYAN));
                mid(bx, by + kh / 2, kw, lit ? on : A(LAP_CYAN | LAP_BRIGHT), arrow[ry][cx]);
            }
    }
    const int fx = pad_split, fw = W - pad_split;
    for (int rr = 1; rr < h - 1; rr++) for (int c = 1; c < fw - 1; c++) cell(fx + c, y + rr, ' ', f ? go : A(LAP_GREEN));
    box(fx, y, fw, h, A(f ? LAP_GREEN | LAP_BRIGHT : LAP_GREEN));
    mid(fx, y + h / 2, fw, f ? go : A(LAP_GREEN | LAP_BRIGHT), kind == LAP_HID_MOUSE ? "CLICK" : "( 1 )");
    return h;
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
/* ---- the device in 3D -------------------------------------------------------
   The same device as the ASCII picture, drawn with the board's 3D engine:
   the controller leans toward the held direction, a pressed key sinks and
   lights, the stick sits where the last report put it, the mouse rides its
   mat as far as the reports have moved it. Every movement is a key held or
   a report sent. VIEW (V) swaps to the ASCII picture. */
static l3_scene *sc;
static int sc_w, sc_h, m_body, m_grip, m_key, m_lit, m_stick, m_mat;
static float tilt_p, tilt_r;          /* eased lean, degrees */
static bool scene_ready(int w, int h) {
    if (!sc) {
        sc = l3_create(w, h);
        if (!sc) return false;
        static const uint8_t body[] = {LAP_BLACK, 8, 8, LAP_WHITE}, grip[] = {LAP_BLACK, 8, 8},
                             key[] = {LAP_BLACK, LAP_BLUE, 12, 15}, lit[] = {LAP_GREEN, 10, 15},
                             stick[] = {LAP_BLACK, 8, LAP_YELLOW, 11}, mat[] = {LAP_BLACK, 8};
        m_body = l3_material(sc, body, 4, .25f, 0);
        m_grip = l3_material(sc, grip, 3, .1f, L3_GRAIN);
        m_key = l3_material(sc, key, 4, .5f, 0);
        m_lit = l3_material(sc, lit, 3, .6f, L3_GLOW);
        m_stick = l3_material(sc, stick, 4, .4f, 0);
        m_mat = l3_material(sc, mat, 2, 0, L3_GRAIN);
        l3_outline(sc, LAP_BLACK);
        l3_sky(sc, LAP_DOT_CLEAR, LAP_DOT_CLEAR);
        l3_shadows(sc, false);
    } else if ((w != sc_w || h != sc_h) && !l3_resize(sc, w, h))
        return false;
    sc_w = w; sc_h = h;
    return true;
}
static void scene_free(void) {
    if (sc) l3_destroy(sc);
    sc = NULL;
}
/* a box placed in the device's own frame */
static void part(const l3_xform *dev, l3_vec at, l3_vec half, float round, int mat) {
    const l3_xform local = l3_pose(at, l3_quat_euler(0, 0, 0), 1);
    const l3_xform t = l3_mul(dev, &local);
    if (round > 0) l3_rbox(sc, &t, half, round, mat);
    else l3_box(sc, &t, half, mat);
}
static void cyl(const l3_xform *dev, l3_vec base, float hgt, float r, int mat) {
    l3_cylinder(sc, l3_apply(dev, base), l3_apply(dev, l3_add(base, l3v(0, hgt, 0))), r, mat);
}
static int scene_draw(int y, int h, bool l, bool r, bool u, bool d, bool f) {
    if (h < 6 || !scene_ready(W, h)) return 0;
    /* lean toward what is held, eased so a tap is a nod, not a jump */
    const float want_p = (float)(d - u) * 9, want_r = (float)(l - r) * 9;
    tilt_p += (want_p - tilt_p) * .35f;
    tilt_r += (want_r - tilt_r) * .35f;
    l3_begin(sc);
    l3_sun(sc, l3v(-.4f, -1, -.5f), .85f, .22f);
    if (kind == LAP_HID_GAMEPAD) {
        /* square-on from above and in front, scaled to fill the width */
        l3_camera_ortho(sc, l3v(0, 5, 3.2f), l3v(0, 0, .25f), 2.9f);
        const l3_xform dev = l3_pose(l3v(0, 0, 0), l3_quat_euler(0, tilt_p, tilt_r), 1);
        part(&dev, l3v(0, 0, 0), l3v(2.2f, .3f, .8f), .3f, m_body);
        l3_capsule(sc, l3_apply(&dev, l3v(-1.7f, -.05f, .3f)), l3_apply(&dev, l3v(-2.05f, -.2f, 1.15f)), .48f, m_grip);
        l3_capsule(sc, l3_apply(&dev, l3v(1.7f, -.05f, .3f)), l3_apply(&dev, l3v(2.05f, -.2f, 1.15f)), .48f, m_grip);
        /* the D-pad: four arms round a hub, a held arm down and lit */
        const l3_vec dp = l3v(-1.35f, .36f, -.05f);
        part(&dev, dp, l3v(.2f, .07f, .2f), 0, m_key);
        const struct { float x, z; bool on; } arm[4] = {{0, -.4f, u}, {0, .4f, d}, {-.4f, 0, l}, {.4f, 0, r}};
        for (int i = 0; i < 4; i++)
            part(&dev, l3v(dp.x + arm[i].x, dp.y - (arm[i].on ? .08f : 0), dp.z + arm[i].z),
                 l3v(.2f, .08f, .2f), .04f, arm[i].on ? m_lit : m_key);
        /* the stick, where the last report put it */
        const float sx = pad_x / 127.f * .28f, sz = pad_y / 127.f * .28f;
        cyl(&dev, l3v(.2f, .28f, .3f), .1f, .42f, m_body);
        l3_sphere(sc, l3_apply(&dev, l3v(.2f + sx, .62f, .3f + sz)), .27f, pad_x || pad_y ? m_lit : m_stick);
        /* button 1, and three that are drawn but not sent */
        cyl(&dev, l3v(1.4f, .28f, -.05f), f ? .03f : .14f, .27f, f ? m_lit : m_key);
        cyl(&dev, l3v(1.85f, .28f, -.4f), .1f, .2f, m_grip);
        cyl(&dev, l3v(.95f, .28f, -.4f), .1f, .2f, m_grip);
        cyl(&dev, l3v(1.4f, .28f, -.72f), .1f, .2f, m_grip);
    } else if (kind == LAP_HID_KEYBOARD) {
        l3_camera_ortho(sc, l3v(0, 5, 2.6f), l3v(0, 0, .1f), 2.9f);
        const l3_xform dev = l3_pose(l3v(0, 0, 0), l3_quat_euler(0, tilt_p * .3f, 0), 1);
        part(&dev, l3v(0, 0, 0), l3v(2.7f, .14f, 1.05f), .08f, m_body);
        for (int row = 0; row < 4; row++)
            for (int c = 0; c < 12; c++)
                part(&dev, l3v(-2.35f + c * .43f + (row & 1) * .1f, .2f, -.75f + row * .4f),
                     l3v(.16f, .06f, .15f), .03f, m_key);
        part(&dev, l3v(0, f ? .14f : .2f, .9f), l3v(1.15f, .06f, .14f), .03f, f ? m_lit : m_key);
    } else {
        /* the mouse on its mat: it has travelled as far as the reports moved it, wrapped */
        l3_camera_ortho(sc, l3v(0, 5, 2.8f), l3v(0, 0, 0), 3.2f);
        { const l3_xform pad = l3_pose(l3v(0, -.4f, 0), l3_quat_euler(0, 0, 0), 1); l3_rbox(sc, &pad, l3v(2.5f, .04f, 1.7f), .03f, m_mat); }
        float mx = (float)(mouse_x % 600) / 150.f, mz = (float)(mouse_y % 400) / 150.f;
        if (mx > 2) mx -= 4;
        if (mx < -2) mx += 4;
        if (mz > 1.33f) mz -= 2.67f;
        if (mz < -1.33f) mz += 2.67f;
        const l3_xform dev = l3_pose(l3v(mx, 0, mz), l3_quat_euler(tilt_r * 2, 0, 0), 1);
        l3_ellipsoid(sc, &dev, l3v(.55f, .32f, .85f), m_body);
        part(&dev, l3v(-.22f, f ? .2f : .26f, -.5f), l3v(.2f, .05f, .25f), .04f, f ? m_lit : m_key);
        part(&dev, l3v(.22f, .26f, -.5f), l3v(.2f, .05f, .25f), .04f, m_key);
        cyl(&dev, l3v(0, .22f, -.5f), .08f, .05f, m_grip);
    }
    l3_end(sc);
    l3_show(sc, 0, y);
    /* one line of what the picture means, in words */
    if (kind == LAP_HID_GAMEPAD) put(1, y + h - 1, A(LAP_YELLOW), "STICK %+4d,%+4d  BUTTON 1 %s", pad_x, pad_y, f ? "down" : "up");
    else if (kind == LAP_HID_MOUSE) put(1, y + h - 1, A(LAP_YELLOW), "moved %+d,%+d  %s", mouse_x, mouse_y, f ? "clicking" : "");
    else put(1, y + h - 1, A(LAP_GREEN), "SPACES SENT %u", spaces);
    return h;
}
static void app_leave(void) {
    leave();
    scene_free();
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
    pad_read();
    const bool left = lap_key_down(LAP_KEY_LEFT) || t_l, right = lap_key_down(LAP_KEY_RIGHT) || t_r;
    const bool up = lap_key_down(LAP_KEY_UP) || t_u, down = lap_key_down(LAP_KEY_DOWN) || t_d;
    const bool fire = lap_key_down(128 + ' ') || t_f;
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
        /* arrows move 4 a report; the trackpad moves what the finger moved */
        int dx = (right - left) * 4 + acc_x / 2, dy = (down - up) * 4 + acc_y / 2;
        dx = dx > 127 ? 127 : dx < -127 ? -127 : dx;
        dy = dy > 127 ? 127 : dy < -127 ? -127 : dy;
        report[1] = (uint8_t)(int8_t)dx;
        report[2] = (uint8_t)(int8_t)dy;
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
            const int r = lap_hid_device_send(device, report, n);
            if (r != LAP_IO_EBUSY) result = r;  /* busy: the last report is still going out */
            if (!r) {
                acc_x = acc_y = 0;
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
    const int kr = lap_ui_keys_rows(3), bottom = H - kr;
    put(0, 0, A(LAP_CYAN | LAP_BRIGHT), "BOARD GAMEPAD");
    put(15, 0, FAINT, "%u reports  %u events", reports, events);
    put(0, 1, FAINT, "Pair from the PC or phone, then hold the pad.");
    int y = 3;
    y += link(y) + 1;
    y += chips(y) + 1;
    /* the touch pad gets its room first: it is how the board is played */
    /* 9 rows at least, so each D-pad key is 3 rows: its frame and its arrow */
    int ph = bottom - y > 40 ? 12 : 9;
    const int art_rows = kind == LAP_HID_MOUSE ? 9 : 8;
    const int room = bottom - y - ph - 1;
    /* no picture fits (landscape): the pad takes the rows instead of leaving them blank */
    if (!(!view_ascii && room >= 8) && room < art_rows + 1) {
        ph = bottom - y - 1 > 12 ? 12 : bottom - y - 1;
        if (ph < 3) ph = 3;
    }
    if (!view_ascii && room >= 8) {
        const int sh = room > 34 ? 16 : room > 24 ? 14 : room - 2 > 8 ? 8 : room - 2;
        y += scene_draw(y, sh, left, right, up, down, fire) + 1;
    } else if (room >= art_rows + 1) {
        y += device_art(y, left, right, up, down, fire) + 1;
    }
    if (!status.connected && (left || right || up || down || fire))
        put(0, y - 1, A(LAP_YELLOW | LAP_BRIGHT), "held, but nothing is sent until a host joins");
    y += pad_draw(y, ph, left, right, up, down, fire) + 1;
    if (bottom - y >= 4) y += report_strip(y) + 1;
    if (bottom - y >= 9) y += descriptor(y, 6) + 1;
    const int gh = bottom - y - 2;
    if (gh >= 3) rate_graph(y, gh > 16 ? 16 : gh);
    char kname[12];
    snprintf(kname, sizeof(kname), "%s", kind == LAP_HID_KEYBOARD ? "KEYBOARD" : kind == LAP_HID_MOUSE ? "MOUSE" : "GAMEPAD");
    const lap_btn_t keys[3] = {
        {device > 0 ? "STOP" : "OPEN", device > 0 ? (status.connected ? "joined" : "pairing") : "closed", device > 0 ? 's' : 'a', device > 0, !supported, false},
        {"TYPE", kname, 't', false, false, false},
        {"VIEW", view_ascii ? "ASCII" : "3D", 'v', false, false, false},
    };
    lap_ui_keys(0, bottom, W, kr, keys, 3, -1);
}
static bool touch(int col, int row) {
    if (row >= H - lap_ui_keys_rows(3)) {
        const int b = lap_ui_key_hit(col, row);
        if (b == 0) { if (device > 0) leave(); else enter(); }
        else if (b == 1) set_kind(kind % 3 + 1);
        else if (b == 2) view_ascii = !view_ascii;
        return true;
    }
    if (row == chip_y)
        for (int i = 0; i < 3; i++)
            if (col >= chip_x[i] && col < chip_x[i + 1]) { set_kind(i + 1); return true; }
    return true;   /* the pad is read while held, not on release */
}
LAP_ICON_PX("........cccc........", ".......c....c.......", "........cccc........", "....................",
            "....................", "....................", "..fffffffffffffffff.", "..7777777777777777..",
            "..777f777777779777..", ".77fffff7777c777a77.", ".7777f77777777b7777.", ".777777777777777777.",
            ".777777......777777.", ".77777........77777.", ".7777..........7777.", "...7............7...",
            "....................", "....................");

LAP_APP(.id = "board_gamepad", .name = "BOARD GAMEPAD", .sub = "BLE keyboard/mouse/gamepad",
        .version = "1.0.3", .author = "LakeShark", .flags = LAP_CAP_RADIO_TX | LAP_CAP_HID_DEVICE,
        .color = LAP_CYAN, .enter = enter, .leave = app_leave, .draw = draw, .key = key, .touch = touch);
