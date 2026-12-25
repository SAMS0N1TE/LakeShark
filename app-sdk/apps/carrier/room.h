/* Rooms on foot, drawn at the full dots of the glass in every picture.
 *
 * lap3d traces any shape anywhere and pays for it at every dot. A room is flat
 * faces: each is one plane, 1/depth runs straight across it, so a face is filled a
 * row at a time and only what shows in the end is lit, once a dot. Same sun, lamps,
 * fog and ordered dither as lap3d. The picture is always whole and always this size. */
#ifndef CARRIER_ROOM_H
#define CARRIER_ROOM_H
#include "lap3d.h"

bool room_open(int cols, int rows);             /* cells; two dots across and three down in each. False: no memory */
bool room_open_dots(int w, int h);              /* any size, for room_image; the same shape of dot */
void room_close(void);
void room_size(int *w, int *h);
int  room_material(const uint8_t *inks, int n, float spec, bool unlit);     /* dark to bright; keeps its number until room_close */

void room_sun(l3_vec dir, float strength, float ambient);
void room_lamp(int slot, l3_vec at, float strength, float range);           /* four; strength 0 is off */
void room_fog(uint8_t ink, float from, float to);
/* What throws the sun's shadows: boxes, middle and half size in turns. Worked out again only when they or the sun's direction change. */
void room_shadows(const l3_vec *boxes, int n);

void room_begin(l3_vec eye, l3_vec fwd, float fov);     /* degrees up and down */
/* After room_begin: a line in `ink` where two things meet, but `rim` on the upper and left edge of what carries `tag`. */
void room_outline(int ink, int tag, int rim);
void room_tag(int tag);                                 /* of the faces that follow */
void room_mesh(const l3_mesh *m, const l3_xform *at, int mat, bool both_sides);     /* at NULL: where it is */
void room_disc(l3_vec c, l3_vec n, float r, int mat);
void room_end(void);                                    /* lights what shows */

/* On the finished picture, hidden by what stands in front; before room_end they wait for it. */
#define ROOM_AIR 0x40           /* with the ink: hangs free. Without it a line lies on a face */
#define ROOM_WIDE 0x20          /* two dots across */
void room_line(l3_vec a, l3_vec b, uint8_t ink);
void room_point(l3_vec p, float size, uint8_t ink);     /* dots across */
void room_ball(l3_vec c, float r, int mat);
bool room_project(l3_vec p, float *x, float *y);        /* dots */
void room_show(int x, int y);                           /* as characters, from this cell on */
void room_image(int x, int y, int cols, int rows);      /* as a picture over these cells */
uint8_t *room_dots(void);
int room_faces(void);
#endif
