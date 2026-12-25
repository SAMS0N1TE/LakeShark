/* Offline replay is local to MAP. Never mutate a radio, the persistent
 * node directory or the user's selected aircraft. Request before entry. */
#if defined(LS_CARTOCORE_HOST) || CONFIG_LS_DEV_CONSOLE
#define MAP_NYC 1
#define MAP_AIR_CAP 150
static atomic_uint ny_request;
static unsigned ny_scene;
static EXT_RAM_BSS_ATTR adsb_aircraft_t ny_air[MAP_AIR_CAP];
static const struct { char name[9]; int32_t lat,lon; int16_t track,alt,kt,heli; } ny_tracks[]={
#include "../../../../../bench/nyc_air.inc"
};
static const struct { char name[6]; int32_t lat,lon; int16_t located,hops,age; } ny_nodes[]={
#include "../../../../../bench/nyc_mesh.inc"
};
static const struct { char source[8]; int32_t lat,lon,temp,rh,pa; } ny_sites[]={
#include "../../../../../bench/nyc_sites.inc"
};
_Static_assert(sizeof ny_tracks/sizeof *ny_tracks==MAP_AIR_CAP,"NYC air capacity");

void ls_map_nyc(unsigned scene)
{
    if(scene<=2) ny_request=scene;
}

static const adsb_aircraft_t *map_air(int slot)
{
    return ny_scene==1 ? ny_air+slot : adsb_state_get(slot);
}

static int map_squawk(int slot)
{
    return ny_scene==1 ? (slot==148?7700:1200) : adsb_state_squawk(slot);
}

static void ny_start(void)
{
    ny_scene=ny_request;
    if(!ny_scene) return;
    s_kept_zoom=-1; /* a replay must never save a view */
    ls_map_center(40.7549,-73.984);
#ifdef ESP_PLATFORM
    ls_map_zoom_by(12-ls_map_zoom());
#endif
    if(ny_scene!=1) return;
    int64_t now=esp_timer_get_time();
    for(int i=0;i<MAP_AIR_CAP;i++) {
        adsb_aircraft_t *a=ny_air+i;
        *a=(adsb_aircraft_t){.active=true,.pos_valid=true,.icao=0xc00100+i,
            .altitude=ny_tracks[i].alt,.velocity=ny_tracks[i].kt,.heading=ny_tracks[i].track,
            .lat=ny_tracks[i].lat/1e7,.lon=ny_tracks[i].lon/1e7,
            .altitude_valid=true,.velocity_valid=true,.heading_valid=true,.heading_is_track=true,
            .pos_ts_us=now,.last_seen_us=now,.emitter_tc=4,.emitter_ca=ny_tracks[i].heli?7:3};
        memcpy(a->callsign,ny_tracks[i].name,sizeof(a->callsign));
    }
    s_sel=SEL_AIR;
    s_sel_icao=ny_air[149].icao;
    s_card_hidden=true;
    s_track=false;
    s_layers|=L_AIR|L_MESH|L_PLACES;
    for(int i=0;i<10;i++) {
        lap_observation_t r={.size=sizeof(r),.version=1,.source=LAP_OBS_BEAM,
            .flags=LAP_OBS_REPLAY|LAP_OBS_UNVERIFIED|LAP_OBS_LOCATED,
            .reporter=1+i,.seq=(uint32_t)(now/1000),.metric=i<5?LAP_OBS_TEMP:LAP_OBS_FIX,
            .value=i<5?ny_sites[i].temp:0,.fix_age=2,.error_m=14,
            .lat_e7=i<5?ny_sites[i].lat:407540000+i*11000,
            .lon_e7=i<5?ny_sites[i].lon:-739842000-i*21000};
        snprintf(r.name,sizeof r.name,"BEAM%02d",i+1);
        ls_obs_put(&r,now/1000);
    }
}

#define MAP_AIR_COUNT (ny_scene==1 ? MAP_AIR_CAP : ADSB_MAX_TRACKED)
#else
#define MAP_AIR_CAP ADSB_MAX_TRACKED
#define MAP_AIR_COUNT ADSB_MAX_TRACKED
#define map_air adsb_state_get
#define map_squawk adsb_state_squawk
#endif
