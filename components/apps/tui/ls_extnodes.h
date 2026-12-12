#pragma once
#include <stdbool.h>
#include <stdint.h>

#define LS_EXTNODES_MAX 48

typedef struct {
    char src[4];
    uint32_t id;
    char name[24];
    char short_name[6];
    double lat, lon;
    int64_t heard_us;
    int16_t rssi_tenths, snr_tenths;
    uint8_t hops;
    bool has_pos;
} ls_extnode_t;

bool ls_extnode_is_mark(const ls_extnode_t *n);
void ls_extnode_put(const ls_extnode_t *n);
int  ls_extnodes(ls_extnode_t *out, int max);
int  ls_extmarks(ls_extnode_t *out, int max);
void ls_extnodes_clear(const char *src);
