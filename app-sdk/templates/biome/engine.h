#pragma once
#include <stdint.h>
/* 32-byte, data-only scene. See README for the wire format. */
typedef struct {
    uint8_t magic[3], skin, rgb[9], chance, gain, decay;
    uint8_t rule[4][4]; /* match, output, probability, rotation mask */
} Pack;
_Static_assert(sizeof(Pack)==32, "pack layout");
/* Studio links multiple projects into one simulator. Reuse its per-app prefix. */
#ifdef lap_main
#define BM_PAIR(a,b) a##b
#define BM_JOIN(a,b) BM_PAIR(a,b)
#define edit BM_JOIN(lap_main,_biome_edit)
#define valid BM_JOIN(lap_main,_biome_valid)
#define reset BM_JOIN(lap_main,_biome_reset)
#define render BM_JOIN(lap_main,_biome_render)
#define width BM_JOIN(lap_main,_biome_width)
#define height BM_JOIN(lap_main,_biome_height)
#define ticks BM_JOIN(lap_main,_biome_ticks)
#define inputs BM_JOIN(lap_main,_biome_inputs)
#define sky_seed BM_JOIN(lap_main,_biome_sky_seed)
#endif
Pack *edit(void);
int valid(void);
void reset(int portrait, int scene);
uint16_t *render(int activity, int strength, int packets);
int width(void);
int height(void);
int ticks(void);
void inputs(int count,int show,int sim,int mesh);
void sky_seed(uint32_t seed);
