/* Experimental, ROM 1.24 only. ABI and default packet ring layout:
 * Alex Beal, lr2021-re (MIT notice in lr2021_air_image.h).
 * No firmware patch, interrupts or changes to the FIFO registers. */
#include "lr2021_air_image.h"
#include "../../../app-sdk/lib/lap_air_pairs.h"

static const cop_image_t COP_AIR = {
    lr_air_image, sizeof(lr_air_image)/4, COP_HELLO_SCAN, 1, "AIR1"
};

static esp_err_t air_start_locked(void)
{
    esp_err_t err = cop_state_ok_locked();
    if (err != ESP_OK) return err;
    err = cop_upload_image_locked(&COP_AIR);
    if (err == ESP_ERR_INVALID_CRC || err == ESP_ERR_INVALID_RESPONSE) {
        s_recovered = false;
        ESP_LOGW(TAG,"chip air upload failed, reset and retry");
        err = recover_locked("chip air retry");
        if (err == ESP_OK) err = cop_upload_image_locked(&COP_AIR);
    }
    /* Exercise the same instruction sequence before using a live verdict. */
    const uint8_t cases[][5] = {{3,0x55,0x69,0x96,0xaa}, {3,0x50,0x55,0x55,0x55},
                                {3,0x40,0x55,0x55,0x55}, {3,0,0,0,0}};
    for (unsigned i=0; err==ESP_OK && i<4; i++) {
        uint8_t answer[8];
        bool drop;
        err = cop_call_locked(cases[i],5,answer,8,20);
        if (err==ESP_OK && (!lap_air_pair_reply(cases[i]+1,answer,&drop) || drop!=(i>=2)))
            err = ESP_ERR_INVALID_RESPONSE;
    }
    return err;
}

static esp_err_t air_restore_locked(bool rx)
{
    return cop_finish_locked(rx,"chip air done");
}

static unsigned air_filter_locked(unsigned n)
{
    /* Direct packet RAM access depends on the ROM layout. For an unknown
     * layout, use the documented FIFO read and send only the first four
     * bytes to AIR1 through its tested command interface. Both paths check
     * the echo and mask before dropping a candidate. */
    uint8_t answers[MODES_QMAX][8];
    uint32_t base, size;
    if (!air_rx.inspected && !air_rx.faults &&
        (lr20xx_read_reg32(0xF30028u,&base)!=ESP_OK ||
         lr20xx_read_reg32(0xF30030u,&size)!=ESP_OK ||
         (base!=0x6140 && base!=0x806140) || size!=232))
        air_rx.copied=true;
    if (air_rx.copied && lr20xx_read_rx_fifo(ms.q,n*MODES_FRAME)!=ESP_OK) {
        air_rx.faults++;
        return MODES_QMAX+1;
    }
    unsigned checked=0;
    int64_t start=esp_timer_get_time();
    for (;checked<n && !air_rx.faults;checked++) {
        uint8_t args[5]={1,(uint8_t)air_rx.offset};
        if (air_rx.copied) {
            args[0]=3;
            memcpy(args+1,ms.q+checked*MODES_FRAME,4);
        }
        if (!s_cop_loaded || s_cop_image!=&COP_AIR ||
            cop_call_locked(args,air_rx.copied?5:2,answers[checked],8,20)!=ESP_OK) {
            air_rx.faults++;
            break;
        }
        air_rx.offset=(air_rx.offset+MODES_FRAME)%232;
    }
    air_rx.command_us+=(uint32_t)(esp_timer_get_time()-start);
    /* ReadRxFifo is the only documented way to advance the hardware read
     * pointer without clearing pending arrivals. Preserve normal recovery. */
    if (!air_rx.copied && lr20xx_read_rx_fifo(ms.q,n*MODES_FRAME)!=ESP_OK) {
        air_rx.faults++;
        return MODES_QMAX+1;
    }
    air_rx.last_kept=false;
    unsigned kept=0;
    for (unsigned i=0;i<n;i++) {
        uint8_t *f=ms.q+i*MODES_FRAME;
        if (i<checked) {
            bool drop;
            air_rx.inspected++;
            if (!lap_air_pair_reply(f,answers[i],&drop)) air_rx.mismatch++;
            else if (drop) {
                air_rx.reject++;
                if (air_rx.mode==2) continue;
            }
        }
        if (kept!=i) memcpy(ms.q+kept*MODES_FRAME,f,MODES_FRAME);
        air_rx.last_kept=i+1==n;
        kept++;
    }
    return kept;
}

LR_CMD air_command(int argc, char **argv)
{
    if (!ls_lora_hw_lock_wait()) return lr_busy();
    int rc=0;
    if (argc==3 && !ms.active) {
        if (!strcmp(argv[2],"off")) air_request=0;
        else if (!strcmp(argv[2],"shadow")) air_request=1;
        else if (!strcmp(argv[2],"on")) air_request=2;
        else rc=1;
    } else if (argc!=2) rc=1;
    const unsigned requested=air_request;
    const air_stats_t s=air_rx;
    ls_lora_hw_unlock();
    printf("experimental air next=%u session=%u checked=%lu mismatch=%lu rejected=%lu faults=%lu command_us=%lu polls=%lu poll_us=%lu copied=%u\n",
           requested,s.mode,(unsigned long)s.inspected,(unsigned long)s.mismatch,
           (unsigned long)s.reject,(unsigned long)s.faults,(unsigned long)s.command_us,
           (unsigned long)s.polls,(unsigned long)s.poll_us,(unsigned)s.copied);
    return rc;
}
