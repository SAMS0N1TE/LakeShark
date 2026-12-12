#ifndef LS_ULS_H
#define LS_ULS_H
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t hz;
    float km;
    uint16_t others;
    uint8_t mode, cls, radius_km, individual;
    char call[11];
    char svc[3];
    char name[32];
    char city[21];
} ls_uls_hit_t;

int ls_uls_find(const char *path, uint64_t hz, uint32_t tol_hz, double lat, double lon, float max_km,
                ls_uls_hit_t *out, int cap);
const char *ls_uls_mode_name(unsigned mode);
void ls_uls_words(const ls_uls_hit_t *h, char *who, unsigned who_cap, char *note, unsigned note_cap);

#ifdef __cplusplus
}
#endif
#endif
