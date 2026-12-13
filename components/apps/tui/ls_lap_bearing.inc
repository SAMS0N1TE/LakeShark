/* API 2.14: the bearing map and the judged heading for apps (ls_bearing.h).
 * Included by sys, after the sensors, so every runtime links it. The board
 * judges its own heading and motion (ls_bearing_live.c); the bench takes
 * the host's motion snapshot as an OK heading. Maps live in PSRAM, four per
 * app context, and go when the app closes (ls_lap_bearing_end). */
#include "ls_bearing.h"

#define P4_BRG_MAX 4
static LS_LAP_POOL ls_brg_map_t *p4_brg_slots[LS_LAP_CONTEXTS][P4_BRG_MAX];
#define p4_brg (p4_brg_slots[ls_lap_context_index()])

static ls_brg_map_t *brg_map(int h)
{
  return ls_lap_api_inside() && h >= 1 && h <= P4_BRG_MAX ? p4_brg[h - 1] : NULL;
}

/* The field worker at its quick pace, as lap_motion asks for it. */
static void brg_field(void)
{
#if SENSOR_DEVICE
  if (!p4_sys.field && ls_field_start()) { p4_sys.field = true; ls_field_watch(true); }
#endif
}

/* The heading and motion as the board sees them now. */
static void brg_live(ls_brg_live_t *l)
{
#if SENSOR_DEVICE
  ls_brg_live(l);
#else
  memset(l, 0, sizeof(*l));
  lap_motion_t m;
  const bool mo = lap_motion(&m);
  const float deg = mo ? (m.true_heading >= 0 ? m.true_heading : m.heading) : -1;
  l->imu = mo;
  l->head = (ls_brg_head_t){ deg >= 0 ? LS_BRG_HEAD_OK : LS_BRG_HEAD_NONE, deg >= 0 ? deg : NAN, 8.0f, deg >= 0 ? "" : "NO HEADING" };
  if (mo) { l->pitch = m.pitch; l->roll = m.roll; }
#endif
}

void ls_lap_bearing_end(void)
{
  for (int i = 0; i < P4_BRG_MAX; i++) {
    free(p4_brg[i]);
    p4_brg[i] = NULL;
  }
}

int lap_bearing_open(void)
{
  if (!ls_lap_api_inside()) return LAP_RX_EINVAL;
  for (int i = 0; i < P4_BRG_MAX; i++) {
    if (p4_brg[i]) continue;
#if SENSOR_DEVICE
    p4_brg[i] = heap_caps_calloc(1, sizeof(ls_brg_map_t), MALLOC_CAP_SPIRAM);
#else
    p4_brg[i] = calloc(1, sizeof(ls_brg_map_t));
#endif
    if (!p4_brg[i]) return LAP_RX_ENOMEM;
    ls_brg_clear(p4_brg[i]);
    brg_field();
    return i + 1;
  }
  return LAP_RX_EBUSY;
}

void lap_bearing_close(int h)
{
  if (!brg_map(h)) return;
  free(p4_brg[h - 1]);
  p4_brg[h - 1] = NULL;
}

void lap_bearing_clear(int h) { ls_brg_clear(brg_map(h)); }
void lap_bearing_hold(int h, bool held) { ls_brg_hold(brg_map(h), held); }

int lap_bearing_add(int h, float level_db, float heading_deg, uint32_t flags)
{
  ls_brg_map_t *m = brg_map(h);
  if (!m || !isfinite(level_db) || (flags & ~(uint32_t)LAP_BEARING_WEIGH)) return LAP_RX_EINVAL;
  ls_brg_live_t l;
  brg_live(&l);
  /* An app's own heading (a burst's, a recording's) is taken as given. */
  if (heading_deg >= 0 && isfinite(heading_deg))
    l.head = (ls_brg_head_t){ LS_BRG_HEAD_OK, fmodf(heading_deg, 360.0f), 8.0f, "" };
  return ls_brg_add(m, &l.head, l.motion, flags & LAP_BEARING_WEIGH, level_db, (int64_t)ls_lap_av_now() * 1000) ? 1 : 0;
}

int lap_bearing_fix(int h, int method, lap_bearing_fix_t *out)
{
  ls_brg_map_t *m = brg_map(h);
  if (!m || !out || !sensor_out(out, sizeof(*out)) || (method != LAP_BEARING_PEAK && method != LAP_BEARING_NULL))
    return LAP_RX_EINVAL;
  ls_brg_fix_t f;
  ls_brg_fix(m, method == LAP_BEARING_NULL ? LS_BRG_NULL : LS_BRG_PEAK, (int64_t)ls_lap_av_now() * 1000, 0, &f);
  memset(out, 0, sizeof(*out));
  out->size = sizeof(*out); out->version = 1;
  out->valid = f.valid; out->ambiguous = f.ambiguous; out->held = m->frozen; out->why_out = m->why_out;
  out->confidence = (int16_t)f.confidence; out->trend = (int16_t)f.trend; out->coverage = (int16_t)f.coverage;
  out->bearing = f.bearing; out->spread = f.spread; out->alt = f.alt;
  out->contrast = f.contrast; out->heat = f.heat;
  out->level = f.level; out->floor = f.floor; out->top = f.top; out->fresh = f.fresh;
  out->samples = m->filed; out->kept_out = m->kept_out;
  return 0;
}

int lap_bearing_bins(int h, float *out, int n)
{
  ls_brg_map_t *m = brg_map(h);
  if (!m || !out || n <= 0 || !sensor_out(out, sizeof(float) * (size_t)(n < LS_DF_BINS ? n : LS_DF_BINS))) return LAP_RX_EINVAL;
  float b[LS_DF_BINS];
  ls_brg_bins(m, b);
  if (n > LS_DF_BINS) n = LS_DF_BINS;
  memcpy(out, b, sizeof(float) * (size_t)n);
  return n;
}

int lap_motion_state(lap_motion_state_t *out)
{
  if (!ls_lap_api_inside() || !out || !sensor_out(out, sizeof(*out))) return LAP_RX_EINVAL;
  brg_field();
  ls_brg_live_t l;
  brg_live(&l);
  memset(out, 0, sizeof(*out));
  out->size = sizeof(*out); out->version = 1;
  if (!l.imu) { snprintf(out->why, sizeof(out->why), "%s", "NO COMPASS"); out->heading = out->sigma = -1; return LAP_RX_ENODEV; }
  out->head_state = l.head.state; out->motion = l.motion;
  out->heading = isfinite(l.head.deg) ? l.head.deg : -1;
  out->sigma = isfinite(l.head.sigma) ? l.head.sigma : -1;
  out->pitch = l.pitch; out->roll = l.roll;
  out->flips = l.flips; out->shakes = l.shakes;
  snprintf(out->why, sizeof(out->why), "%s", l.head.why ? l.head.why : "");
  return 0;
}
