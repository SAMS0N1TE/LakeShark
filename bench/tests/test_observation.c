#include "ls_observation.h"
#include "ls_nodes.h"
#include "../../app-sdk/include/lakeshark_app.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

_Static_assert(sizeof(ls_node_t)==104 && sizeof(lap_node_t)==112, "node ABI");
static lap_observation_t event(unsigned seq) {
    return (lap_observation_t){.size=sizeof(lap_observation_t),.version=1,
        .source=LAP_OBS_BEAM,.reporter=123,.seq=seq,.metric=LAP_OBS_WIFI,
        .flags=LAP_OBS_LOCATED,.value=-820,.error_m=12};
}
int main(int argc,char **argv) {
    assert(argc==2);
    ls_obs_point points[LS_OBS_CAP];
    unsigned rev=0;
    if(!strcmp(argv[1],"join")) {
        lap_observation_t r=event(1);
        r.flags=0;
        assert(!ls_obs_put(&r,0));
        r=event(2); r.fix_age=16;
        assert(!ls_obs_put(&r,1));
        r=event(3); r.error_m=101;
        assert(!ls_obs_put(&r,2));
        ls_obs_step();
        assert(ls_obs_snapshot(points,&rev)<0 && ls_obs_counts().unlocated==3);
        r=event(4);
        assert(!ls_obs_put(&r,3));
        r.radio=5;
        assert(!ls_obs_put(&r,4));
        r.seq=5;
        assert(!ls_obs_put(&r,2));
        r.lat_e7=-900000001;
        assert(ls_obs_put(&r,6)<0);
        ls_obs_step();
        assert(ls_obs_snapshot(points,&rev)==1);
        assert(points[0].sample.lat_e7==0 && points[0].sample.lon_e7==0 && points[0].count==1);
        ls_obs_stats s=ls_obs_counts();
        assert(s.duplicate==1 && s.late==1 && s.invalid==1);
    } else {
        for(unsigned i=1;i<=6600;i++) {
            lap_observation_t r=event(i);
            unsigned ms=i<=6000?10*i:60000+100*(i-6000);
            assert(!ls_obs_put(&r,ms));
            r.radio++;
            assert(!ls_obs_put(&r,ms));
            if(i%5==0) ls_obs_step();
        }
        ls_obs_stats s=ls_obs_counts();
        assert(s.accepted==6600 && s.duplicate==6600 && !s.full);
        assert(ls_obs_snapshot(points,&rev)==1 && points[0].count==6600);
        int dropped=0;
        for(unsigned i=0;i<500;i++) {
            lap_observation_t r=event(6601+i);
            if(ls_obs_put(&r,130000)) dropped++;
        }
        assert(dropped==468 && ls_obs_counts().full==468);
        lap_observation_t r=event(1); r.source=LAP_OBS_MT;
        assert(!ls_obs_put(&r,130000));
        for(int i=0;i<3;i++) ls_obs_step();
        assert(ls_obs_snapshot(points,&rev)==2);
    }
    puts("OK");
}
