/* Write only new files in the P4's own media directory. */
#include "driver/jpeg_encode.h"
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
static FILE *tv_new_file(const char *prefix,const char *ext,char *path,size_t max)
{
    if(!path||max<36)return NULL;
    char stamp[40];
    int year,month,day;
    if(mux_gps&&sscanf(mux_date,"%d-%d-%d",&year,&month,&day)==3&&year>=2000&&year<2100&&
       month>=1&&month<=12&&day>=1&&day<=31&&tv_h<24&&tv_m<60&&tv_s<60)
        snprintf(stamp,sizeof(stamp),"%04d%02d%02d-%02d%02d%02d",year,month,day,tv_h,tv_m,tv_s);
    else snprintf(stamp,sizeof(stamp),"up%010lu",(unsigned long)(esp_timer_get_time()/1000));
    if(mkdir("/sdcard/tv",0775)&&errno!=EEXIST)return NULL;
    for(int i=0;i<100;i++){
        char suffix[8]="";
        if(i)snprintf(suffix,sizeof(suffix),"-%02d",i);
        int len=snprintf(path,max,"/sdcard/tv/%s-%s%s.%s",prefix,stamp,suffix,ext);
        if(len<0||(size_t)len>=max)return NULL;
        int fd=open(path,O_WRONLY|O_CREAT|O_EXCL,0664);
        if(fd<0){if(errno==EEXIST)continue;return NULL;}
        FILE *f=fdopen(fd,"wb");
        if(!f)close(fd);
        return f;
    }
    return NULL;
}
esp_err_t tv_lab_snap(char *path,size_t n)
{
    if(!path||n<36)return ESP_ERR_INVALID_ARG;
    path[0]=0;
    tv_lab_frame_t pic;
    if(!tv_lab_frame_acquire(&pic))return ESP_ERR_INVALID_STATE;
    unsigned w=pic.width,h=pic.height;
    jpeg_encode_memory_alloc_cfg_t mem={.buffer_direction=JPEG_ENC_ALLOC_INPUT_BUFFER};
    size_t in_size,out_size;
    uint8_t *in=jpeg_alloc_encoder_mem(w*h*2,&mem,&in_size);
    if(in)memcpy(in,pic.pixels,w*h*2);
    tv_lab_frame_release(&pic);
    if(!in)return ESP_ERR_NO_MEM;
    mem.buffer_direction=JPEG_ENC_ALLOC_OUTPUT_BUFFER;
    uint8_t *out=jpeg_alloc_encoder_mem(w*h*2,&mem,&out_size);
    if(!out){free(in);return ESP_ERR_NO_MEM;}
    jpeg_encode_cfg_t fmt={.width=w,.height=h,.src_type=JPEG_ENCODE_IN_FORMAT_RGB565,
        .sub_sample=JPEG_DOWN_SAMPLING_YUV420,.image_quality=91};
    uint32_t size=0;
    esp_err_t err=tv_hw_jpeg_encode(&fmt,in,w*h*2,out,out_size,&size);
    if(err==ESP_OK){
        FILE *f=tv_new_file("snap","jpg",path,n);
        if(!f)err=ESP_FAIL;
        else{
            size_t done=fwrite(out,1,size,f);
            if(fclose(f)||done!=size||!size)err=ESP_FAIL;
        }
    }
    free(in);free(out);
    return err;
}
