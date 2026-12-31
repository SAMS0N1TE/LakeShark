/* Gamepads, BLE keys/mouse and touch all use the focused input queue.
   The screen draws what the queue says: a pad whose sticks, triggers, d-pad
   and buttons light from the selected device's state, each stick's recent
   path in braille, every axis on a centre-zero meter, the touch contacts on
   a small screen, the last events as they came, and with an IMU a cube
   turned by the board's own tilt and heading. Nothing moves unless the
   input or the sensor did. */
#include <lakeshark_app.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
static lap_input_device_t devices[LAP_INPUT_DEVICES_MAX];
static lap_input_device_state_t state;
static lap_motion_sample_t motion;
static unsigned events;
static int device_count, selected;
static bool imu, have_motion, have_state;

/* each stick's last positions, from the events as they arrived */
#define TRAIL 24
static int16_t trail[2][TRAIL][2];
static int trail_n[2];
/* the last events, newest last */
#define LOG 16
static struct { uint8_t kind; uint32_t device, buttons; int8_t dx, dy; int16_t a0, a1; uint32_t at; } log_[LOG];
static int log_n;

static int W, H;
#define A(fg) LAP_ATTR((fg), LAP_BLACK)
#define FAINT A(LAP_BLACK | LAP_BRIGHT)
static void put(int x, int y, uint8_t a, const char *fmt, ...) {
  if (y < 0 || y >= H || x >= W) return;
  char b[96];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(b, sizeof(b), fmt, ap);
  va_end(ap);
  if (x < 0) return;
  if ((int)strlen(b) > W - x) b[W - x] = 0;
  lap_put_str(x, y, b, a);
}
static void cell(int x, int y, int16_t ch, uint8_t a) {
  if (x >= 0 && x < W && y >= 0 && y < H) lap_put_cell(x, y, ch, a);
}

/* ---- a small braille canvas ------------------------------------------- */
static uint8_t dots[18][32];
static int dw, dh;
static void bclear(int w, int h) { dw = w; dh = h; memset(dots, 0, sizeof(dots)); }
static void bdot(int x, int y) {
  static const uint8_t bit[2][4] = {{0x01, 0x02, 0x04, 0x40}, {0x08, 0x10, 0x20, 0x80}};
  if (x >= 0 && y >= 0 && x < dw * 2 && y < dh * 4) dots[y / 4][x / 2] |= bit[x & 1][y & 3];
}
static void bline(int x0, int y0, int x1, int y1) {
  int dx = x1 > x0 ? x1 - x0 : x0 - x1, dy = y1 > y0 ? y1 - y0 : y0 - y1;
  int sx = x0 < x1 ? 1 : -1, sy = y0 < y1 ? 1 : -1, e = dx - dy;
  for (int k = 0; k < 256; k++) {
    bdot(x0, y0);
    if (x0 == x1 && y0 == y1) break;
    int e2 = 2 * e;
    if (e2 > -dy) { e -= dy; x0 += sx; }
    if (e2 < dx) { e += dx; y0 += sy; }
  }
}
static void bshow(int x, int y, uint8_t a) {
  for (int r = 0; r < dh; r++)
    for (int c = 0; c < dw; c++)
      if (dots[r][c]) cell(x + c, y + r, LAP_BRAILLE(dots[r][c]), a);
}

/* ---- input ------------------------------------------------------------- */
static void enter(void) {
  lap_caps_t caps;
  lap_caps(&caps, sizeof(caps));
  imu = (caps.hardware & LAP_HW_IMU) != 0;
  if (imu)
    lap_motion_subscribe(LAP_MOTION_ACCEL | LAP_MOTION_GYRO | LAP_MOTION_MAG |
                             LAP_MOTION_RAW | LAP_MOTION_HEADING,
                         100);
  events = 0;
  selected = 0;
  log_n = 0;
  trail_n[0] = trail_n[1] = 0;
  have_motion = have_state = false;
}
static void leave(void) {
  if (imu)
    lap_motion_subscribe(0, 0);
}
static void note(const lap_input_event2_t *e) {
  if (log_n == LOG) { memmove(log_, log_ + 1, sizeof(log_) - sizeof(log_[0])); log_n--; }
  log_[log_n].kind = e->event.kind;
  log_[log_n].device = e->device;
  log_[log_n].buttons = e->gamepad_buttons;
  log_[log_n].dx = e->dpad_x;
  log_[log_n].dy = e->dpad_y;
  log_[log_n].a0 = e->event.kind == LAP_INPUT_GAMEPAD ? e->axes[0] : e->event.x;
  log_[log_n].a1 = e->event.kind == LAP_INPUT_GAMEPAD ? e->axes[1] : e->event.y;
  log_[log_n].at = lap_millis();
  log_n++;
  if (e->event.kind != LAP_INPUT_GAMEPAD) return;
  if (device_count > 0 && e->device != devices[selected].id) return;
  for (int s = 0; s < 2; s++) {
    if (trail_n[s] == TRAIL) { memmove(trail[s], trail[s] + 1, sizeof(trail[0]) - sizeof(trail[0][0])); trail_n[s]--; }
    trail[s][trail_n[s]][0] = e->axes[s * 2];
    trail[s][trail_n[s]][1] = e->axes[s * 2 + 1];
    trail_n[s]++;
  }
}

/* ---- the pad ------------------------------------------------------------ */
static bool btn(int b) { return have_state && (state.gamepad_buttons >> b & 1u); }
/* a trigger, 0..32767, as a meter of ticks */
static void trigger(int x, int y, const char *name, int v, uint8_t hue) {
  const int w = 10, n = have_state ? v * w / 32767 : 0;
  put(x, y, have_state && v ? A(hue) : FAINT, "%s", name);
  cell(x + 3, y, '[', FAINT);
  for (int c = 0; c < w; c++) cell(x + 4 + c, y, c < n ? '|' : '.', c < n ? A(c >= w - 2 ? LAP_RED | LAP_BRIGHT : hue) : FAINT);
  cell(x + 4 + w, y, ']', FAINT);
}
/* a stick in its well: 9 x 5, its trail in braille, the stick itself bright */
static void stick(int x, int y, int s, uint8_t hue, bool click) {
  const uint8_t fr = click ? A(LAP_YELLOW | LAP_BRIGHT) : have_state ? A(hue & 7) : FAINT;
  put(x, y, fr, ".-------.");
  for (int r = 1; r < 4; r++) { cell(x, y + r, '|', fr); cell(x + 8, y + r, '|', fr); }
  put(x, y + 4, fr, "'-------'");
  cell(x + 4, y + 2, '+', FAINT);
  cell(x + 2, y + 2, '.', FAINT); cell(x + 6, y + 2, '.', FAINT);
  cell(x + 4, y + 1, '.', FAINT); cell(x + 4, y + 3, '.', FAINT);
  if (!have_state) return;
  bclear(7, 3);
  for (int i = 0; i < trail_n[s]; i++)
    bdot((trail[s][i][0] + 32767) * 13 / 65534, (trail[s][i][1] + 32767) * 11 / 65534);
  bshow(x + 1, y + 1, A(hue & 7));
  const int px = (state.axes[s * 2] + 32767) * 13 / 65534, py = (state.axes[s * 2 + 1] + 32767) * 11 / 65534;
  bclear(7, 3);
  bdot(px, py); bdot(px + 1, py); bdot(px, py + 1); bdot(px + 1, py + 1);
  bshow(x + 1, y + 1, A(hue | LAP_BRIGHT));
}
static void key_glyph(int x, int y, const char *t, bool on, uint8_t hue) {
  put(x, y, on ? LAP_ATTR(LAP_BLACK, hue) : have_state ? A(hue & 7) : FAINT, "%s", t);
}
/* The controller outline with everything on it. 15 rows. */
static int pad(int y) {
  const int x = (W - 48) / 2 > 0 ? (W - 48) / 2 : 0;
  const uint8_t body = have_state ? A(LAP_WHITE) : FAINT;
  trigger(x + 2, y, "LT", state.axes[4], LAP_MAGENTA | LAP_BRIGHT);
  trigger(x + 32, y, "RT", state.axes[5], LAP_MAGENTA | LAP_BRIGHT);
  y++;
  static const char *const shell[13] = {
      "   .------.                        .------.   ",
      " .'        '----------------------'        '. ",
      "/                                            \\",
      "|                                            |",
      "|                                            |",
      "|                                            |",
      "|                                            |",
      "|                                            |",
      "|                                            |",
      "|                                            |",
      " \\            .----------------.            / ",
      "  '----------'                  '----------'  ",
      "",
  };
  for (int r = 0; r < 12; r++) put(x + 1, y + r, body, "%s", shell[r]);
  key_glyph(x + 5, y, " L1 ", btn(4), LAP_CYAN);
  key_glyph(x + 39, y, " R1 ", btn(5), LAP_CYAN);
  /* the d-pad, lit by direction */
  const int dx = have_state ? state.dpad_x : 0, dy = have_state ? state.dpad_y : 0;
  const int px = x + 7, py = y + 3;
  key_glyph(px + 3, py, "^", dy < 0, LAP_GREEN);
  key_glyph(px, py + 1, "<-", dx < 0, LAP_GREEN);
  cell(px + 3, py + 1, '+', body);
  key_glyph(px + 5, py + 1, "->", dx > 0, LAP_GREEN);
  key_glyph(px + 3, py + 2, "v", dy > 0, LAP_GREEN);
  /* select and start */
  key_glyph(x + 19, y + 3, "[7]", btn(6), LAP_WHITE);
  key_glyph(x + 27, y + 3, "[8]", btn(7), LAP_WHITE);
  /* the face buttons, numbered as the device reports them */
  const int fx = x + 35, fy = y + 2;
  key_glyph(fx + 3, fy, "(4)", btn(3), LAP_YELLOW);
  key_glyph(fx, fy + 1, "(3)", btn(2), LAP_BLUE);
  key_glyph(fx + 6, fy + 1, "(2)", btn(1), LAP_RED);
  key_glyph(fx + 3, fy + 2, "(1)", btn(0), LAP_GREEN);
  /* the sticks */
  stick(x + 12, y + 5, 0, LAP_CYAN, btn(8));
  stick(x + 26, y + 5, 1, LAP_MAGENTA, btn(9));
  return 14;
}
/* every button bit, numbered */
static int buttons(int y) {
  unsigned more = 0;
  for (int b = 16; b < 32; b++) more += btn(b);
  put(0, y, A(LAP_WHITE), "BUTTONS %s", have_state ? "as the device numbers them" : "");
  if (more) put(36, y, A(LAP_YELLOW | LAP_BRIGHT), "+%u above 16", more);
  int x = 0;
  for (int b = 0; b < 16 && x + 3 <= W; b++, x += 3) {
    const bool on = btn(b);
    put(x, y + 1, on ? LAP_ATTR(LAP_BLACK, LAP_YELLOW | LAP_BRIGHT) : have_state ? A(LAP_YELLOW) : FAINT, "%2d", b + 1);
  }
  return 2;
}
/* six axes on centre-zero meters (the triggers from the left) */
static int axes(int y) {
  static const char *const names[6] = {"LX", "LY", "RX", "RY", "LT", "RT"};
  static const uint8_t hues[6] = {LAP_CYAN, LAP_CYAN, LAP_MAGENTA, LAP_MAGENTA, LAP_GREEN, LAP_GREEN};
  const int mw = W - 3 - 8 > 40 ? 40 : W - 3 - 8, mid = 3 + mw / 2;
  for (int i = 0; i < 6; i++) {
    const int v = have_state ? state.axes[i] : 0;
    const bool centred = i < 4;
    put(0, y + i, A(hues[i] | LAP_BRIGHT), "%s", names[i]);
    for (int c = 0; c < mw; c++) cell(3 + c, y + i, centred && 3 + c == mid ? '|' : c % 4 ? '.' : ':', FAINT);
    if (have_state) {
      const int from = centred ? mid : 3, to = centred ? mid + v * (mw / 2) / 32767 : 3 + v * (mw - 1) / 32767;
      for (int c = from < to ? from : to; c <= (from < to ? to : from); c++)
        cell(c, y + i, c == to ? 'o' : '=', A(c == to ? hues[i] | LAP_BRIGHT : hues[i]));
    }
    put(4 + mw, y + i, have_state ? A(LAP_WHITE | LAP_BRIGHT) : FAINT, "%6d", v);
  }
  return 6;
}
/* the contacts on a small screen, the size of the app's own area */
static void touch(int x, int y, int w, int h) {
  const uint8_t fr = have_state && state.contact_count ? A(LAP_YELLOW) : FAINT;
  put(x, y, fr, ".");
  for (int c = 1; c < w - 1; c++) { cell(x + c, y, '-', fr); cell(x + c, y + h - 1, '-', fr); }
  cell(x + w - 1, y, '.', fr); cell(x, y + h - 1, '\'', fr); cell(x + w - 1, y + h - 1, '\'', fr);
  for (int r = 1; r < h - 1; r++) { cell(x, y + r, '|', fr); cell(x + w - 1, y + r, '|', fr); }
  put(x + 2, y, fr, " TOUCH %u ", have_state ? state.contact_count : 0);
  int cw = 8, ch = 16;
  lap_cell_px(&cw, &ch);
  const int sw = W * (cw > 0 ? cw : 8), sh = H * (ch > 0 ? ch : 16);
  for (unsigned i = 0; have_state && i < state.contact_count && i < LAP_CONTACTS_MAX; i++) {
    const int cx = x + 1 + state.contacts[i].x * (w - 2) / (sw > 0 ? sw : 1);
    const int cy = y + 1 + state.contacts[i].y * (h - 2) / (sh > 0 ? sh : 1);
    cell(cx, cy, '0' + (int)(state.contacts[i].id % 10), LAP_ATTR(LAP_BLACK, LAP_YELLOW | LAP_BRIGHT));
    if (i == 0) put(x + 2, y + h - 1, A(LAP_YELLOW | LAP_BRIGHT), " %u at %d,%d ", state.contacts[0].id, state.contacts[0].x, state.contacts[0].y);
  }
}
/* The board itself as a cube, turned by the IMU's pitch, roll and heading. */
static void cube(int x, int y, int w, int h) {
  const uint8_t fr = have_motion ? A(LAP_CYAN) : FAINT;
  put(x, y, fr, "IMU");
  if (!imu) { put(x + 4, y, FAINT, "none on this board"); return; }
  const lap_motion_t *m = &motion.motion;
  const float d = 0.01745329f, p = have_motion ? m->pitch * d : 0, r = have_motion ? m->roll * d : 0;
  const float yaw = have_motion && m->heading >= 0 ? m->heading * d : 0;
  static const int8_t v[8][3] = {{-1, -1, -1}, {1, -1, -1}, {1, 1, -1}, {-1, 1, -1}, {-1, -1, 1}, {1, -1, 1}, {1, 1, 1}, {-1, 1, 1}};
  static const uint8_t e[12][2] = {{0, 1}, {1, 2}, {2, 3}, {3, 0}, {4, 5}, {5, 6}, {6, 7}, {7, 4}, {0, 4}, {1, 5}, {2, 6}, {3, 7}};
  int sx[8], sy[8];
  const int bw = w < 32 ? w : 32, bh = h - 2 < 18 ? h - 2 : 18;
  const float cx = (float)bw, cy = (float)bh * 2.0f, sc = fminf((float)bh * 1.25f, (float)bw / 1.9f);
  for (int i = 0; i < 8; i++) {
    /* a flat board: wide, deep, thin; yaw about z, then pitch about x, roll about y */
    float X = v[i][0] * 1.2f, Y = v[i][1] * 0.8f, Z = v[i][2] * 0.2f;
    float t = X * cosf(yaw) - Y * sinf(yaw); Y = X * sinf(yaw) + Y * cosf(yaw); X = t;
    t = Y * cosf(p) - Z * sinf(p); Z = Y * sinf(p) + Z * cosf(p); Y = t;
    t = X * cosf(r) + Z * sinf(r); Z = -X * sinf(r) + Z * cosf(r); X = t;
    /* seen from the front and a little above */
    const float ys = Y * 0.55f - Z * 0.85f, k = 3.0f / (3.0f + Y * 0.8f + Z * 0.5f);
    sx[i] = (int)(cx + X * sc * k * 1.15f);
    sy[i] = (int)(cy + ys * sc * k);
  }
  bclear(bw, bh);
  for (int i = 0; i < 12; i++) bline(sx[e[i][0]], sy[e[i][0]], sx[e[i][1]], sy[e[i][1]]);
  bshow(x, y + 1, have_motion ? A(LAP_CYAN | LAP_BRIGHT) : FAINT);
  /* the top face's screen corner, so which way is up reads */
  bclear(bw, bh);
  bline(sx[4], sy[4], sx[6], sy[6]);
  bshow(x, y + 1, have_motion ? A(LAP_MAGENTA | LAP_BRIGHT) : FAINT);
  if (!have_motion) { put(x + 4, y, FAINT, "waiting for a sample"); return; }
  put(x + 4, y, A(LAP_WHITE), "p%+.0f r%+.0f", (double)m->pitch, (double)m->roll);
  lap_motion_status_t st;
  memset(&st, 0, sizeof(st));
  lap_motion_status(&st);
  if (m->heading >= 0 && st.heading_sigma_deg >= 0)
    put(x, y + h - 1, A(LAP_YELLOW), "hdg %.0f +/-%.0f %lums q%lx", (double)m->heading, (double)st.heading_sigma_deg,
        (unsigned long)st.period_ms, (unsigned long)st.quality);
  else if (m->heading >= 0)
    put(x, y + h - 1, A(LAP_YELLOW), "hdg %.0f  %lums q%lx", (double)m->heading, (unsigned long)st.period_ms,
        (unsigned long)st.quality);
  else put(x, y + h - 1, FAINT, "no heading %lums q%lx", (unsigned long)st.period_ms, (unsigned long)st.quality);
}
static void events_list(int y, int rows) {
  put(0, y, A(LAP_WHITE), "LAST EVENTS");
  if (!log_n) { put(12, y, FAINT, "none yet"); return; }
  const uint32_t now = lap_millis();
  for (int i = 0; i < log_n && i < rows - 1; i++) {
    const int k = log_n - 1 - i;
    const bool fresh = now - log_[k].at < 600;
    const uint8_t t = fresh ? A(LAP_GREEN | LAP_BRIGHT) : A(LAP_WHITE);
    const int r = y + 1 + i;
    switch (log_[k].kind) {
    case LAP_INPUT_GAMEPAD:
      put(0, r, t, "%c PAD  #%-3lu btn %04lx dpad %+d,%+d  L %+6d,%+6d", fresh ? '>' : ' ', (unsigned long)log_[k].device,
          (unsigned long)(log_[k].buttons & 0xFFFF), log_[k].dx, log_[k].dy, log_[k].a0, log_[k].a1);
      break;
    case LAP_INPUT_CONTACT_DOWN: case LAP_INPUT_CONTACT_MOVE: case LAP_INPUT_CONTACT_UP:
      put(0, r, A(fresh ? LAP_YELLOW | LAP_BRIGHT : LAP_YELLOW), "%c TOUCH #%-3lu %s at %d,%d", fresh ? '>' : ' ', (unsigned long)log_[k].device,
          log_[k].kind == LAP_INPUT_CONTACT_DOWN ? "down" : log_[k].kind == LAP_INPUT_CONTACT_UP ? "up  " : "move",
          log_[k].a0, log_[k].a1);
      break;
    case LAP_INPUT_DEVICE_CONNECTED: case LAP_INPUT_DEVICE_DISCONNECTED:
      put(0, r, A(fresh ? LAP_CYAN | LAP_BRIGHT : LAP_CYAN), "%c LINK #%-3lu %s", fresh ? '>' : ' ', (unsigned long)log_[k].device,
          log_[k].kind == LAP_INPUT_DEVICE_CONNECTED ? "connected" : "gone");
      break;
    default:
      put(0, r, FAINT, "%c key/pointer event %u", fresh ? '>' : ' ', log_[k].kind);
      break;
    }
  }
}

static void draw(void) {
  W = lap_cols();
  H = lap_rows();
  lap_input_event2_t event;
  device_count = lap_input_devices(devices, LAP_INPUT_DEVICES_MAX);
  while (lap_input_next2(&event, sizeof(event)) > 0) {
    events++;
    note(&event);
  }
  if (device_count < 0) device_count = 0;
  if (selected >= device_count)
    selected = 0;
  have_state = device_count > 0 && lap_input_device_state(devices[selected].id, &state, sizeof(state)) == 0;
  if (!have_state) memset(&state, 0, sizeof(state));
  if (imu && lap_motion_next(&motion) > 0) have_motion = true;

  char line[96];
  snprintf(line, sizeof(line), "%d devices  %u events  TAB next", device_count,
           events);
  lap_put_str(0, 0, line, LAP_ATTR(LAP_CYAN, LAP_BLACK));
  /* the devices, the selected one marked */
  int x = 0;
  for (int i = 0; i < device_count && x < W; i++) {
    const lap_input_device_t *d = &devices[i];
    const char *k = d->classes & LAP_DEVICE_GAMEPAD ? "PAD" : d->classes & LAP_DEVICE_TOUCH ? "TCH"
                    : d->classes & LAP_DEVICE_MOUSE ? "MSE" : "KEY";
    snprintf(line, sizeof(line), "%s %.14s", k, d->name[0] ? d->name : "device");
    put(x, 1, i == selected ? LAP_ATTR(LAP_BLACK, LAP_GREEN | LAP_BRIGHT) : A(LAP_GREEN), "%s", line);
    x += (int)strlen(line) + 2;
  }
  if (!device_count)
    lap_put_str(0, 1, "Connect HID in LINK, or use the desktop",
                LAP_ATTR(LAP_WHITE, LAP_BLACK));
  int y = 3;
  y += pad(y) + 1;
  y += buttons(y) + 1;
  y += axes(y) + 1;
  /* the touch screen and the cube side by side */
  const int bh = H - y - 10 > 14 ? 14 : H - y - 10 < 7 ? 7 : H - y - 10;
  touch(0, y, W / 2 - 1, bh);
  cube(W / 2 + 1, y, W - W / 2 - 1, bh);
  y += bh + 1;
  events_list(y, H - y);
}
static bool key(lap_key_t k, char ch) {
  (void)ch;
  if (k != LAP_KEY_TAB)
    return false;
  if (device_count)
    selected = (selected + 1) % device_count;
  trail_n[0] = trail_n[1] = 0;
  return true;
}
LAP_ICON_PX("....................", ".....9..............", "...99999............", "...9f999............",
            "...99999............", "...99999............", ".....9..............", ".....7..............",
            ".....7..............", ".....7..............", ".....7....ffff......", ".77777777ffffff7777.",
            ".88888888f8888f8888.", ".8888888888aa88bb88.", ".8888888888aa88bb88.", ".888888888888888888.",
            ".888888888888888888.", "....................");

LAP_APP(.id = "gamepad-tester", .name = "INPUT TEST",
        .sub = "Gamepads, keys and contacts", .version = "1.0.1",
        .author = "LakeShark", .icon = LAP_ICON_STAR, .color = LAP_GREEN,
        .enter = enter, .leave = leave, .draw = draw, .key = key);
