/* Host entry point. The app's C files supply the entire signal path. */
#include "../decoder.h"
#include <stdio.h>
#include <stdlib.h>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

static void page(void *arg, const pager_page_t *p)
{
    (void)arg;
    printf("%u|%u|%u|%llu|%u|%c|%s\n",p->protocol,p->baud,p->levels,
           (unsigned long long)p->address,p->function,p->type,p->text);
}

int main(int argc, char **argv)
{
    if (argc < 3) return 2;
#ifdef _WIN32
    _setmode(_fileno(stdin),_O_BINARY);
#endif
    unsigned rate = (unsigned)atoi(argv[1]);
    int mode = atoi(argv[2]), seam = argc > 3 ? atoi(argv[3]) : -1;
    int16_t iq[2*479];
    int read = 0;
    pager_decoder_reset(rate,mode,page,NULL);
    while (1) {
        int take = 479;
        if (seam == read) { pager_decoder_reset(rate,mode,page,NULL); seam = -1; }
        if (seam > read && seam-read < take) take = seam-read;
        int pairs = (int)fread(iq,4,take,stdin);
        if (!pairs) break;
        pager_decoder_iq(iq,pairs);
        read += pairs;
    }
    return ferror(stdin) ? 1 : 0;
}
