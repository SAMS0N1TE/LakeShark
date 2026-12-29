/* Polygon membership for local areas, including those across longitude 180.
   Keep a separate state per area and subject. Zero starts a new track. */
#pragma once
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
static inline double lap_fence_delta(double lon,double origin)
{
    double d=lon-origin;
    return d>180 ? d-360 : d< -180 ? d+360 : d;
}
static inline bool lap_fence_valid(const double *lat,const double *lon,int n)
{
    if(!lat || !lon || n<3 || n>64) return false;
    double area=0,west=0,east=0;
    for(int i=0,j=n-1;i<n;j=i++) {
        if(!(fabs(lat[i])<=85 && fabs(lon[i])<=180)) return false;
        double x=lap_fence_delta(lon[i],lon[0]);
        if(x<west) west=x;
        if(x>east) east=x;
        area+=x*(lat[j]-lat[0])-lap_fence_delta(lon[j],lon[0])*(lat[i]-lat[0]);
    }
    return east-west<180 && fabs(area)>1e-13;
}
/* +1 entry, -1 exit, 0 initial observation, invalid fix or unchanged.
   Boundary points count as inside. Validate the polygon once before use. */
static inline int lap_fence_update(const double *lat,const double *lon,int n,
                                   double y,double longitude,uint8_t *state)
{
    if(!lat || !lon || !state || n<3 || n>64 || !(fabs(y)<=90 && fabs(longitude)<=180)) return 0;
    double x=lap_fence_delta(longitude,lon[0]);
    bool in=false;
    for(int i=0,j=n-1;i<n;j=i++) {
        double a=lap_fence_delta(lon[j],lon[0]),b=lap_fence_delta(lon[i],lon[0]);
        double u=lat[j],v=lat[i];
        double side=(b-a)*(y-u)-(v-u)*(x-a);
        if(fabs(side)<1e-14 && (a-x)*(b-x)<=0 && (u-y)*(v-y)<=0) { in=true; break; }
        if((u>y)!=(v>y) && ((side>0)==(v>u))) in=!in;
    }
    uint8_t old=*state;
    *state=in ? 2 : 1;
    return old && old!=*state ? (in?1:-1) : 0;
}
