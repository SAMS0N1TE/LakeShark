/* Environment metrics retain presence independently of zero and missing fields. */
#include "mt_proto.h"
#include <assert.h>
#include <math.h>
#include <string.h>
int main(void)
{
    unsigned char message[]={13,123,0,0,0,26,15,13,0,0,0,0,21,0,0,0,0,29,0,0,0,0};
    float temp=-4.5f, pressure=1013.25f;
    memcpy(message+8,&temp,4);
    memcpy(message+18,&pressure,4);
    mt_environment_t e;
    assert(mt_environment_decode(message,sizeof(message),&e));
    assert(e.mask==7 && e.time==123 && e.value[0]==temp && e.value[1]==0 && e.value[2]==pressure);
    assert(!mt_environment_decode(message,sizeof(message)-1,&e));
    pressure=NAN;
    memcpy(message+18,&pressure,4);
    assert(mt_environment_decode(message,sizeof(message),&e) && e.mask==3);
    message[6]=5;
    assert(mt_environment_decode(message,12,&e) && e.mask==1);
    return 0;
}
