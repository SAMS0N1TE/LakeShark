#ifndef MK_H
#define MK_H
#include "../ls_mapkit.h"
#include "mk_log.h"
extern mk_log *mk_book;                 /* NULL until there is room for it */
bool mk_hold(void);                     /* the book is this task's until mk_drop */
void mk_drop(void);
void mk_feed(void);
void mk_photo_step(void);
unsigned mk_photo(unsigned,int,double,double,double,int,int,const uint16_t *,uint16_t *,uint16_t,unsigned);
void mk_seed(int minutes);
/* Seconds since the board started. The simulator starts two hours in, so
   that a made-up past has somewhere to be. */
#ifdef ESP_PLATFORM
enum { MK_EPOCH = 0 };
#else
enum { MK_EPOCH = 7200 };
#endif
uint32_t mk_now(void);
/* The log's word for a selection: a PEER is a MeshCore node. */
int  mk_thing_of(const mk_ref *r);
extern const mk_host *mk_h;

/* mk_app.c */
int  mk_things(void *out, int max, unsigned kinds);
int  mk_track(int kind, uint64_t id, void *out, int max);

/* mk_card.c */
typedef struct { const char *name; char text[44]; uint8_t hue, wide; } mk_field;
typedef struct {
    char title[28], what[24];
    uint8_t hue;
    mk_field f[14];
    int n;
    bool curve, level;                  /* a line of value or level */
    int thing;
} mk_card;
bool mk_card_build(mk_card *c, const mk_ref *r, uint32_t past, const mk_at *then);
void mk_add(mk_card *c, const char *name, uint8_t hue, const char *fmt, ...) __attribute__((format(printf, 4, 5)));
void mk_name(char *out, size_t cap, const mk_ref *r);
bool mk_where(const mk_ref *r, double *lat, double *lon);
void mk_range(char *out, size_t cap, double metres);
void mk_height(char *out, size_t cap, double metres);
void mk_ago(char *out, size_t cap, uint32_t s);
void mk_from(char *out, size_t cap, double lat0, double lon0, double lat1, double lon1);
uint8_t mk_hue(uint8_t kind, uint8_t sub);
#endif
