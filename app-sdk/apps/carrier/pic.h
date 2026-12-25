#ifndef CARRIER_PIC_H
#define CARRIER_PIC_H
#include "lap3d.h"

#define PIC_EDGE 40             /* the outline's own number: pic_edges gives it an ink */
#define PIC_HULL 251            /* the l3_tag of your own ship */
/* After l3_end: the outline in `line`, but a rim of light where your hull meets
   what is above it or on the side the light comes from. */
void pic_edges(l3_scene *sc, uint8_t line, uint8_t rim);
#endif
