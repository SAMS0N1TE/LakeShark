#include "ls_geo_live.h"
#include <assert.h>
#include <stdio.h>
static int64_t us;
int64_t esp_timer_get_time(void) { return us; }

int main(void)
{
    heat_view view={0};
    geo_sample p={.series=GEO_SERIES(GEO_WIFI,0,6),.value=-900,.flags=GEO_RECEIVER};
    for(int i=0;i<64;i++) heat_feed(&p);
    p.series=GEO_SERIES(GEO_BLE,0,0);
    heat_feed(&p);
    for(int i=0;i<3;i++) heat_tick(); /* MAP closed */
    heat_choice=heat_mode(GEO_WIFI,0,12);
    heat_tick();
    assert(heat_copy(&view) && view.count==1 && view.drops==32);
    assert(view.bin[0].mean==-900 && view.bin[0].n==32);
    heat_tick();
    assert(!heat_copy(&view));
    heat_choice=heat_mode(GEO_WIFI,0,12)|(1u<<24);
    heat_tick();
    assert(heat_copy(&view) && !view.count);
    heat_choice=heat_mode(GEO_BLE,0,12);
    heat_tick();
    assert(heat_copy(&view) && view.count==1 && view.bin[0].n==1);
    us=604800000000LL;
    p.utc=us/1000;
    p.value=-600;
    p.series=GEO_SERIES(GEO_WIFI,0,6);
    for(int i=0;i<32;i++) heat_feed(&p);
    for(int i=0;i<2;i++) heat_tick();
    heat_choice=heat_mode(GEO_WIFI,3,12)|(2u<<24);
    heat_tick();
    assert(heat_copy(&view) && view.count==1 && view.bin[0].n==64);
    assert(view.bin[0].mean==-700 && view.bin[0].peak==-600);
    heat_choice=heat_mode(GEO_WIFI,1,12);
    heat_tick();
    assert(heat_copy(&view) && view.count==1 && view.bin[0].mean==-600);
    for(int i=0;i<5;i++) {
        unsigned age[]={99,63,41,19,0};
        unsigned density[]={1,2,4,6,8};
        for(int j=0;j<2;j++)
            assert(__builtin_popcount(geo_dots(age[i],100,8,j))==density[i]);
        assert(geo_colour(-1000+120*i)==i);
    }
    assert(!geo_dots(101,100,1,0) && !geo_dots(10,100,0,1));
    puts("OK");
}
