/* Host entry point: one clean signal from stdin, noise added here, and how the
   page comes out. noise RATE TRIES TEXT CAPCODE OFFSET_HZ SNR...
   SNR is in 12.5 kHz. A line for each: whole, with gaps, other text (percent),
   strange receivers, letters wrong and shown as sure, wrong and shown as mended. */
#include "lap_pager.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

static const char *said;
static unsigned long long cap, state = 88172645463325252ull;
static int whole, gaps, wrong, strange, sure_bad, mended_bad;
static double u(void)
{
    state ^= state << 13; state ^= state >> 7; state ^= state << 17;
    return (double)(state >> 11) / 9007199254740992.0;
}
static void page(void *arg, const lap_pager_page_t *p)
{
    (void)arg;
    if (p->address != cap) { ++strange; return; }
    const size_t n = strlen(said);
    if (!strcmp(p->text,said)) { whole = 1; return; }
    if (strlen(p->text) != n) { wrong = 1; return; }
    int bad = 0;
    for (size_t i = 0; i < n; ++i) if (p->text[i] != said[i] && p->text[i] != LAP_PAGER_LOST) {
        ++bad;
        if (lap_pager_mended(p,(int)i)) ++mended_bad; else ++sure_bad;
    }
    if (bad) wrong = 1; else gaps = 1;
}
static short clip(double v) { return (short)(v > 32767 ? 32767 : v < -32767 ? -32767 : v); }

int main(int argc, char **argv)
{
    if (argc < 7) return 2;
#ifdef _WIN32
    _setmode(_fileno(stdin),_O_BINARY);
#endif
    const unsigned rate = (unsigned)atoi(argv[1]);
    const int tries = atoi(argv[2]), room = 1 << 22;
    const double turn = 6.283185307*atof(argv[5])/rate;
    said = argv[3];
    cap = strtoull(argv[4],NULL,10);
    short *s = malloc((size_t)room*4);
    const int len = (int)fread(s,4,(size_t)room,stdin);
    lap_pager_t *ear = malloc(lap_pager_bytes());
    for (int k = 6; k < argc; ++k) {
        const double sigma = sqrt(rate/12500.0/pow(10,atof(argv[k])/10)/2);
        int w = 0, g = 0, b = 0;
        strange = sure_bad = mended_bad = 0;
        for (int t = 0; t < tries; ++t) {
            whole = gaps = wrong = 0;
            lap_pager_init(ear,rate,0,LAP_PAGER_ALL,page,NULL);
            const int pre = (int)(rate*(0.1+0.1*u())), all = pre+len+(int)rate/8;
            double at = u()*6.283185307;
            short out[2*1024];
            for (int i = 0; i < all;) {
                int m = 0;
                for (; m < 1024 && i < all; ++m, ++i) {
                    double re = 0, im = 0;
                    if (i >= pre && i < pre+len) {
                        const double x = s[2*(i-pre)]/16000.0, y = s[2*(i-pre)+1]/16000.0;
                        re = x*cos(at)-y*sin(at); im = x*sin(at)+y*cos(at);
                    }
                    at = fmod(at+turn,6.283185307);
                    const double r = sigma*sqrt(-2*log(u()+1e-300)), a = 6.283185307*u();
                    out[2*m] = clip((re+r*cos(a))*1500);
                    out[2*m+1] = clip((im+r*sin(a))*1500);
                }
                lap_pager_iq(ear,out,m);
            }
            lap_pager_flush(ear);
            w += whole; g += !whole && gaps; b += !whole && !gaps && wrong;
        }
        printf("%d %d %d %d %d %d\n",100*w/tries,100*g/tries,100*b/tries,strange,sure_bad,mended_bad);
    }
    return 0;
}
