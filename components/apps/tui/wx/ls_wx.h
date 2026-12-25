#pragma once
#include "apps/adsb/uat_weather.h"
#include "apps/fm/aprs.h"
#include "apps/fm/same.h"
#include "../experiments/lr433_dec.h"
#include "../../../lakeshark/core/ls_observation.h"

/* One datum per station. Temperature and humidity are hundredths, pressure
 * Pa, wind cm/s and rain hundredths of a mm. A missing field has no bit. */
enum { WX_T=1, WX_H=2, WX_P=4, WX_W=8, WX_G=16, WX_R=32 };
enum { WX_BEAM=1, WX_APRS, WX_433, WX_915 };
enum { WX_SITES=24, WX_TTL=600 };
typedef struct {
    double lat,lon;
    int64_t received;
    uint64_t site;
    uint32_t boot,seq;
    int temp,rh,pa,wind,gust,rain;
    unsigned flags;
    uint8_t source;
    bool trusted,msl;
    char name[12];
} wx_site;
typedef struct {
    char model[28],id[16];
    int channel;
    double lat,lon;
    bool assigned,have_rain;
    float rain;
} wx_home;
typedef struct { int value,spread; uint8_t ids[3]; } wx_estimate;
typedef struct { uint32_t code,expires; char event[4]; bool partial; } wx_alert;

typedef struct { char call[12]; double lat,lon; } wx_reference;
bool wx_matches(const wx_reference *r,const wx_site *s);
bool wx_aprs(wx_site *s,const aprs_packet_t *p,int64_t now);
bool wx_sensor(wx_site *s,wx_home *pin,const lr433_msg_t *p,uint32_t hz,int64_t now);
bool wx_beam(wx_site *s,const lap_observation_t *p,int64_t received);
bool wx_estimate_at(const wx_site *s,int n,int64_t now,double lat,double lon,
                    bool pressure,wx_estimate *out);
bool wx_same(wx_alert *out,const same_alert_t *msg,int location,uint32_t utc);
int wx_radar_age(const uat_weather_block_t *b,uint32_t utc,int64_t now);
int wx_radar_at(const uat_weather_block_t *b,int n,double lat,double lon,
                uint32_t utc,int64_t now,int *age);
