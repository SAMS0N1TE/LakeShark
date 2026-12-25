#include "../core/ls_mem_plain.h"
/* Part 3. One hardware JPEG per picture. A 90-byte bit map identifies
 * 36x20 MCU positions in row order. Deltas pack 16 MCUs per atlas row. */
static uint16_t *tv_canvas;
static bool tv_has_key;
static unsigned tv_keyframes,tv_deltas,tv_wait_key,tv_tile_count,tv_compressed;
static int tv_update_tiles(void)
{
    if(tv_size<96)return -1;
    const bool small=!memcmp(tv_bits,"T08",3);
    if(!small&&memcmp(tv_bits,"T16",3))return -1;
    unsigned width=small?288:576,height=small?160:320;
    unsigned cols=width/16,tiles=cols*(height/16);
    const bool key=tv_bits[3]=='K';
    if(!key&&tv_bits[3]!='D')return -1;
    unsigned count=tv_bits[4]+256u*tv_bits[5];
    if(!count||count>tiles||(key&&count!=tiles))return -1;
    uint8_t map[90];memcpy(map,tv_bits+6,90);
    unsigned pop=0;
    for(int i=0;i<90;i++)pop+=__builtin_popcount(map[i]);
    if(pop!=count)return -1;
    for(unsigned i=tiles;i<720;i++)if(map[i>>3]&(1u<<(i&7)))return -1;
    if(!key&&tv_width!=(int)width)tv_has_key=false;
    if(!key&&!tv_has_key){tv_wait_key++;return 2;}
    if(!tv_canvas)tv_canvas=ls_mem_plain(heap_caps_malloc(576*320*2,MALLOC_CAP_SPIRAM));
    if(!tv_canvas)return -2;
    unsigned w=key?width:256,h=key?height:16*((count+15)/16);
    int bytes=tv_size-96;
    /* Keep the DMA input aligned regardless of the map length. */
    memmove(tv_bits,tv_bits+96,bytes);
    jpeg_decode_picture_info_t info;
    if(jpeg_decoder_get_info(tv_bits,bytes,&info)!=ESP_OK||info.width!=w||info.height!=h)return -3;
    const jpeg_decode_cfg_t cfg={.output_format=JPEG_DECODE_OUT_FORMAT_RGB565,
        .rgb_order=JPEG_DEC_RGB_ELEMENT_ORDER_BGR,.conv_std=JPEG_YUV_RGB_CONV_STD_BT601};
    uint32_t used=0;
    if(jpeg_decoder_process(tv_jpeg,&cfg,tv_bits,bytes,tv_rgb,tv_out,&used)||used<w*h*2)return -4;
    uint16_t *src=(uint16_t *)tv_rgb;
    if(key){
        memcpy(tv_canvas,src,width*height*2);
        tv_has_key=true;tv_keyframes++;
    }else{
        unsigned tile=0;
        for(unsigned i=0;i<tiles;i++){
            if(!(map[i>>3]&(1u<<(i&7))))continue;
            uint16_t *to=tv_canvas+(i/cols)*16*width+(i%cols)*16;
            const uint16_t *from=src+(tile/16)*16*w+(tile%16)*16;
            for(int row=0;row<16;row++)memcpy(to+row*width,from+row*w,32);
            tile++;
        }
        tv_deltas++;
    }
    tv_width=width;tv_tile_count+=count;tv_compressed+=tv_size;
    frame_stage(tv_id,0,width,height/2,tv_canvas);
    frame_stage(tv_id,1,width,height/2,tv_canvas+width*height/2);
    return 1;
}
