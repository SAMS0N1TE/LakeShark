/* Exercise the actual I2C writes and the monitor byte independently. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "rtl-sdr.h"
#include "tuner_r82xx.h"
#include "rx_gain.h"

static uint8_t regs[256], monitor;
static int fail;
int ls_shim_log_enabled;
int rtlsdr_check_dongle_model(void *dev, const char *a, const char *b) { return 0; }
int rtlsdr_set_bias_tee_gpio(rtlsdr_dev_t *dev, int gpio, int on) { return 0; }
int rtlsdr_i2c_write_fn(void *dev, uint8_t addr, uint8_t *buf, int n)
{
    if (fail && n>1) return -1;
    memcpy(regs+buf[0],buf+1,n-1);
    return n;
}
int rtlsdr_i2c_read_fn(void *dev, uint8_t addr, uint8_t *buf, int n)
{
    memset(buf,0,n);
    if (n>=4) for (int i=0;i<8;++i) buf[3]|=((monitor>>i)&1)<<(7-i);
    return n;
}
#define CHECK(x) do { if (!(x)) { fprintf(stderr,"failed at %d: %s\n",__LINE__,#x); return 1; } } while (0)
int main(void)
{
    rx_meter_t m = {0};
    CHECK(!rx_meter_live(NULL, 50) && !rx_meter_live(&m, 50));
    m.stamp = -25;
    CHECK(rx_meter_live(&m, 50) && !rx_meter_live(&m, 749975));
    m.stamp = 0;
    CHECK(!rx_meter_live(&m, 51));
    struct r82xx_config cfg={.max_i2c_msg_len=8};
    struct r82xx_priv p={.cfg=&cfg};
    for (int plug=0;plug<2;plug++) {
        p=(struct r82xx_priv){.cfg=&cfg};
        memset(regs,0,sizeof(regs));
        for (int app=0;app<4;app++) {
            int step=app%2 ? 197 : 125;
            int code=app%2 ? 0x56 : 0x34;
            CHECK(!r82xx_set_gain(&p,1,step));
            CHECK((regs[5]&31)==(16|(code&15)) && (regs[7]&31)==(code>>4));
            for (int v=0;v<256;v++) {
                monitor=v;
                CHECK(r82xx_manual_gain(&p)==(v==code ? v : -1));
            }
            CHECK(!r82xx_set_gain(&p,0,0));
            CHECK(!(regs[5]&16) && (regs[7]&16));
            CHECK(r82xx_manual_gain(&p)<0);
        }
    }
    fail=1;
    p.skip_unchanged=1;
    CHECK(r82xx_set_gain(&p,1,125)<0);
    fail=0;
    CHECK(!r82xx_set_gain(&p,1,125));
    CHECK((regs[5]&31)==20 && (regs[7]&31)==3);
    return 0;
}
