#include "ls_test.h"
#include "scan_geo.h"
#include "scan_import.h"
#include <math.h>
#include <string.h>

LS_CASE(geographic_filter_handles_range_hysteresis_and_fix_loss)
{
    scan_channel_t c = {.radius_m=10000};
    scan_geo_t s = {0};
    scan_geo_update(&s, &c, 1, true, 0, .08, 1000000, 1000000);
    LS_CHECK(scan_geo_admits(&s,0,1000000));
    scan_geo_update(&s, &c, 1, true, 0, .095, 2000000, 2000000);
    LS_CHECK(scan_geo_admits(&s,0,2000000));
    scan_geo_update(&s, &c, 1, true, 0, .11, 3000000, 3000000);
    LS_CHECK(!scan_geo_admits(&s,0,3000000));
    scan_geo_update(&s, &c, 1, true, 0, .095, 4000000, 4000000);
    LS_CHECK(!scan_geo_admits(&s,0,4000000));
    scan_geo_update(&s, &c, 1, true, 0, 0, 5000000, 5000000);
    scan_geo_update(&s, &c, 1, false, 50, 50, 6000000, 6000000);
    LS_CHECK(scan_geo_admits(&s,0,30000000));
    /* A lost fix holds the last area (tunnels) for SCAN_GEO_HOLD_US. */
    LS_CHECK(scan_geo_admits(&s,0,36000000));
    LS_CHECK(!scan_geo_ready(&s,36000000));
    LS_CHECK(!scan_geo_admits(&s,0,5000000+SCAN_GEO_HOLD_US+1));
}
LS_CASE(geographic_filter_crosses_dateline_and_rejects_stale_or_invalid_fixes)
{
    scan_channel_t c[2] = {{.lon_e7=1799900000,.radius_m=5000},{0}};
    scan_geo_t s = {0};
    scan_geo_update(&s,c,2,true,0,-179.99,1000000,1000000);
    LS_CHECK(scan_geo_admits(&s,0,1000000));
    /* No place and no radius: scanned everywhere. */
    LS_CHECK(scan_geo_admits(&s,1,1000000));
    scan_geo_update(&s,c,2,true,NAN,0,100000000,100000000);
    LS_CHECK(!scan_geo_ready(&s,100000000));
    scan_geo_update(&s,c,2,true,0,0,1000000,100000000);
    LS_CHECK(!scan_geo_ready(&s,100000000));
}
LS_CASE(geographic_filter_gives_a_placed_channel_without_radius_the_default_circle)
{
    scan_channel_t c[2] = {{.lat_e7=0,.lon_e7=3000000},{.lat_e7=0,.lon_e7=5000000}};
    scan_geo_t s = {0};
    scan_geo_update(&s,c,2,true,0,0,1000000,1000000);
    LS_CHECK(scan_geo_admits(&s,0,1000000));   /* 33 km */
    LS_CHECK(!scan_geo_admits(&s,1,1000000));  /* 56 km */
}
LS_CASE(import_line_validates_before_changing_destination)
{
    scan_channel_t c = {0};
    LS_CHECK(scan_import_line("County Dispatch|155000000|P25|1|28.4955|-81.3409|30|1", &c));
    LS_EQ_INT(c.mode,SCAN_MODE_P25); LS_EQ_INT(c.radius_m,30000);
    scan_channel_t before=c;
    const char *bad[]={"Bad|155000000|DMR|1|43|-71|30|0", "Bad|nan|NFM|1|43|-71|30|0",
        "Bad|155000000|P25|1|91|-71|30|0", "Bad|155000000|P25|1|43|-71|-1|0",
        "Bad|155000000|P25|1|43|-71|30|0|extra", "Bad|155000000|P25||43|-71|30|0"};
    for(unsigned i=0;i<sizeof(bad)/sizeof(bad[0]);++i) {
        LS_CHECK(!scan_import_line(bad[i],&c)); LS_CHECK(!memcmp(&before,&c,sizeof(c)));
    }
}

LS_CASE(geographic_filter_handles_large_profile_and_clears_old_tail)
{
    static scan_channel_t c[SCAN_MAX_CHANNELS];
    scan_geo_t s={0};
    for (int i = 0; i < SCAN_MAX_CHANNELS; ++i) c[i].lat_e7 = 800000000; /* far away, default radius */
    c[64].lat_e7=0; c[64].radius_m=10000; c[SCAN_MAX_CHANNELS-1].lat_e7=0; c[SCAN_MAX_CHANNELS-1].radius_m=10000;
    scan_geo_update(&s,c,SCAN_MAX_CHANNELS,true,0,0,1000000,1000000);
    LS_CHECK(scan_geo_admits(&s,64,1000000));
    LS_CHECK(scan_geo_admits(&s,SCAN_MAX_CHANNELS-1,1000000));
    LS_CHECK(!scan_geo_admits(&s,63,1000000));
    scan_geo_update(&s,c,1,true,0,0,2000000,2000000);
    LS_CHECK(!scan_geo_admits(&s,64,2000000));
}
