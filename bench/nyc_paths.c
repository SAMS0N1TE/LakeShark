/* Emit paths for the offline FIELD test archive, using the production decoder.
 * Build with the host CartoCore library and pass both cell files as arguments. */
#include "cartocore/ctile.h"
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

static unsigned char memory[32<<20];
static void number(unsigned x) { fwrite(&x,4,1,stdout); }

int main(int argc,char **argv)
{
#ifdef _WIN32
    _setmode(_fileno(stdout),_O_BINARY);
#endif
    for(int i=1;i<argc;i++) {
        FILE *fp=fopen(argv[i],"rb");
        if(!fp) return 1;
        fseek(fp,0,SEEK_END);
        long len=ftell(fp);
        rewind(fp);
        unsigned char *data=malloc(len);
        if(!data || fread(data,1,len,fp)!=len) return 2;
        fclose(fp);
        cc_ctile file;
        if(!cc_ctile_open((cc_str){data,len},&file)) return 3;
        for(unsigned z=file.zmin;z<=file.zmax;z++) {
            int cx=(int)((1<<z)*(180-73.984)/360);
            int cy=(int)((1<<z)*(.5-asinh(tan(40.7549*M_PI/180))/(2*M_PI)));
            for(int y=cy-2;y<=cy+2;y++) for(int x=cx-2;x<=cx+2;x++) {
                cc_arena arena;
                cc_arena_init(&arena,memory,sizeof memory);
                cc_scene s={0};
                int r=cc_ctile_tile_window(&file,z,x,y,0,0,256,256,&arena,NULL,&s);
                if(r==2) continue;
                if(!r) { fprintf(stderr,"decode %u %d %d\n",z,x,y); return 4; }
                number(z);number(x);number(y);
                for(int k=0;k<16;k++) for(cc_feature *f=s.first[k];f;f=f->next) {
                    number(f->type);
                    number(f->style.fill?f->style.fill:f->style.line);
                    number(f->name.size);
                    fwrite(f->name.data,1,f->name.size,stdout);
                    number(f->count);
                    for(int j=0;j<f->count;j++) {
                        cc_path *p=f->paths+j;
                        number(p->count);
                        for(int a=0;a<p->count;a++) {
                            cc_point q=cc_feature_point(f,p,a);
                            number(q.x);number(q.y);
                        }
                    }
                }
                number(0);
            }
        }
        free(data);
    }
    return 0;
}
