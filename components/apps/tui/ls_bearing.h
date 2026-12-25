/* One bearing map for every finder: FOX HUNT, DRONES FIND, and apps through
   lap_bearing_* (BUGHUNT's HUNT). Turn on the spot while a receiver reports
   a level; each level is filed under the heading it was heard at (ls_df's
   sweep, 72 bins of 5 degrees), and the strongest direction is the answer.

   What this adds over ls_df:
   - a heading is judged before it is used (ls_brg_head_judge): no compass,
     no calibration, a bent field or a tilt the view cannot read keep the
     level out of the map, and on USB without the learner it is "rough";
   - how the board moves (ls_brg_motion_step): still, turning on the spot or
     walking, from the accelerometer and the gyro. A level heard while
     walking is a change of place, not of direction, so it goes to HOTTER /
     COLDER and stays out of the map when weighting is on;
   - two gestures: face down for most of a second, or a firm shake, which the
     screens use to hold (freeze) what they show;
   - a confidence 0..100 from coverage, contrast, lobe width, samples and a
     second lobe, and a hot/cold trend from a fast and a slow average.

   Nothing here touches a sensor, a radio or the screen: ls_bearing_live.c
   reads the board, ls_bearing_view.c draws. The bench feeds this file
   recorded heading and level sequences. */

#ifndef LS_BEARING_H
#define LS_BEARING_H

#include <stdbool.h>
#include <stdint.h>
#include "ls_df.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- the heading, judged ---------------------------------------------- */

enum {
    LS_BRG_HEAD_NONE = 0,   /* no compass, no reading, or a tilt the view cannot read */
    LS_BRG_HEAD_NOCAL,      /* not calibrated: hard iron makes it anything */
    LS_BRG_HEAD_BENT,       /* the field is far from the model: steel or a magnet near */
    LS_BRG_HEAD_ROUGH,      /* usable, but wide: on USB without the learner, or sigma > 20 */
    LS_BRG_HEAD_OK,
    LS_BRG_HEAD_SIM,        /* a console feed (brg head / brg turn): never a real compass */
};
/* Levels are filed only under a heading at least this good. */
#define LS_BRG_HEAD_USABLE(st) ((st) >= LS_BRG_HEAD_ROUGH)

typedef struct {
    bool imu;               /* a supported motion sensor answered */
    bool valid;             /* the solver produced a heading */
    bool low_confidence;    /* the view is indeterminate (held edge-on) */
    bool calibrated, interference, learnt;
    bool usb;               /* on external power: charge current bends the field */
    float deg;              /* true when known, else magnetic */
    float sigma;            /* the learner's 1-sigma, NAN unknown */
} ls_brg_head_in_t;

typedef struct {
    uint8_t state;          /* LS_BRG_HEAD_* */
    float deg;              /* NAN when there is no reading at all */
    float sigma;            /* degrees; a floor per state when unknown */
    const char *why;        /* short reason for anything below OK, "" when OK */
} ls_brg_head_t;

void ls_brg_head_judge(const ls_brg_head_in_t *in, ls_brg_head_t *out);

/* ---- how the board moves ---------------------------------------------- */

enum { LS_BRG_STILL = 0, LS_BRG_TURNING, LS_BRG_WALKING };

typedef struct {
    bool started;
    float var;              /* smoothed (|a| - 1 g)^2, g^2 */
    float yaw;              /* smoothed |turn rate|, deg/s */
    float walk_s, calm_s;   /* how long over / under the walking threshold */
    uint8_t state;          /* LS_BRG_STILL / TURNING / WALKING */
    float clock;            /* seconds since start */
    /* gestures */
    float down_s;           /* face down this long */
    bool down_armed;        /* back face up since the last flip */
    bool over;              /* the last sample was over the shake threshold */
    uint8_t peaks;          /* shake peaks in the current window */
    float first_peak, shake_quiet;
    uint16_t flips, shakes; /* counters: a change is one gesture */
} ls_brg_motion_t;

#define LS_BRG_FLIP_S      0.7f   /* face down this long is a flip */
#define LS_BRG_SHAKE_G     1.7f   /* |a| over this is a shake peak (the part reads to 2 g) */
#define LS_BRG_SHAKE_PEAKS 3      /* within LS_BRG_SHAKE_S */
#define LS_BRG_SHAKE_S     1.2f

void ls_brg_motion_reset(ls_brg_motion_t *m);
/* One sensor sample: a in g, screen axes (flat face up is 0,0,+1);
   yaw_dps the turn rate about the view's up (NAN unknown); dt seconds. */
void ls_brg_motion_step(ls_brg_motion_t *m, const float a[3], float yaw_dps, float dt);
const char *ls_brg_motion_name(int state);

/* ---- the map ---------------------------------------------------------- */

enum { LS_BRG_PEAK = LS_DF_PEAK, LS_BRG_NULL = LS_DF_NULL };

typedef struct {
    ls_df_sweep_t sw;
    float fast, slow;       /* averages of the level for HOTTER / COLDER, dB */
    float level;            /* the latest level heard, NAN none */
    int64_t level_us, filed_us;
    uint32_t filed, kept_out;   /* levels put in the map / kept out of it */
    uint8_t last_head;      /* the heading state of the latest level */
    uint8_t why_out;        /* 0 filed, 1 heading, 2 walking, 3 held */
    bool frozen;            /* held: nothing filed, nothing ages */
    float head_off;         /* the compass's own 1-sigma over the levels filed, degrees */
} ls_brg_map_t;

/* The map forgets a direction not heard for this long. */
#define LS_BRG_AGE_US (45 * 1000000LL)

void ls_brg_clear(ls_brg_map_t *m);
/* One level in dB (any consistent unit). head NULL is no heading. With
   `weigh`, a level heard while walking only moves HOTTER / COLDER. True
   when it went into the map. */
bool ls_brg_add(ls_brg_map_t *m, const ls_brg_head_t *head, int motion, bool weigh,
                float level, int64_t now_us);
void ls_brg_hold(ls_brg_map_t *m, bool frozen);
/* HOTTER (+1) or COLDER (-1) by 2 dB or more, without touching the map:
   the last 1.5 s of levels against the last 8 s. 0 with no level in 5 s. */
int ls_brg_trend(const ls_brg_map_t *m, int64_t now_us, float *heat);

typedef struct {
    bool valid;             /* one direction stands out */
    bool ambiguous;         /* a second lobe nearly as tall, over 60 degrees away */
    float bearing, spread;  /* true degrees (when headings were true), +/- degrees, the compass's own error in it */
    float contrast;         /* strongest minus weakest direction, dB */
    float alt;              /* the second lobe, NAN none */
    int coverage;           /* degrees of the circle heard */
    int confidence;         /* 0..100 */
    int trend;              /* +1 hotter, -1 colder, 0 same or unknown */
    float heat;             /* the fast average over the slow one, dB: how much hotter */
    float level;            /* the latest level, NAN none */
    float floor, top;       /* the weakest and strongest direction, dB */
    float fresh;            /* 1 just filed .. 0 as old as the map keeps */
    uint32_t samples;
} ls_brg_fix_t;

/* Ages (unless held) and reads the map. max_age_us 0 is LS_BRG_AGE_US. */
void ls_brg_fix(ls_brg_map_t *m, int method, int64_t now_us, int64_t max_age_us, ls_brg_fix_t *out);
/* Each 5 degree bin's typical level (the median of its last reads), NAN unheard. */
void ls_brg_bins(const ls_brg_map_t *m, float out[LS_DF_BINS]);
/* "N", "NNE" ... for a bearing in degrees. */
const char *ls_brg_point(float deg);

/* ---- live, from the board (ls_bearing_live.c) -------------------------- */

typedef struct {
    ls_brg_head_t head;
    uint8_t motion;         /* LS_BRG_STILL / TURNING / WALKING */
    uint16_t flips, shakes; /* gesture counters */
    float pitch, roll;      /* degrees in the picture's axes: top raised +, right edge down + */
    bool imu;
} ls_brg_live_t;

/* A finder screen's enter and leave: the field worker reads the sensor at
   its quick pace while one is open. */
void ls_brg_live_begin(void);
void ls_brg_live_end(void);
/* UI task. Steps the motion and gesture state once per new sensor sample. */
void ls_brg_live(ls_brg_live_t *out);
/* A gesture since the counters were last seen, for the gestures switched
   on; updates the counters. */
bool ls_brg_gesture(const ls_brg_live_t *l, uint16_t seen[2], bool flip, bool shake);
/* Console (developer builds only): brg | brg head DEG [S] | brg turn DPS [S] [FROM] | brg off. */
int ls_brg_command(int argc, char **argv);

#ifdef __cplusplus
}
#endif
#endif
