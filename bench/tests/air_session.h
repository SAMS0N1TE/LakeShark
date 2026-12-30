/* Exercise the production queue and loader decisions without a board.
 * The emulated radio provides the same four bytes that ReadRxFifo will
 * return, except when we inject a mismatch, reset or command error. */
#include "esp_err.h"
#define MODES_FRAME 28
#define MODES_QMAX 9
static const uint8_t COP_HELLO_SCAN[1] = {2};
#define ESP_LOGW(...) ((void)0)
#define LR_CMD static int
typedef struct {
    const uint32_t *code;
    unsigned words;
    const uint8_t *hello;
    size_t hello_n;
    const char *tag;
} cop_image_t;
typedef struct {
    unsigned mode, offset;
    bool last_kept, copied;
    uint32_t inspected, mismatch, reject, faults, command_us, poll_us, polls;
} air_stats_t;
static struct { uint8_t q[MODES_QMAX*MODES_FRAME]; bool active; } ms;
static air_stats_t air_rx;
static unsigned air_request, uploads, resets, air_fault, air_index, ring_base;
static bool s_recovered, s_cop_loaded;
static const cop_image_t *s_cop_image;
static uint8_t fifo[8][MODES_FRAME];
static int cop_state_ok_locked(void) { return ESP_OK; }
static int cop_upload_image_locked(const cop_image_t *img)
{
    uint8_t magic[8];
    if (img->code!=lr_air_image || img->words!=sizeof(lr_air_image)/4 ||
        img->hello_n!=1 || run_air(img->hello[0],NULL,magic)!=4 ||
        memcmp(magic,img->tag,4)) return ESP_ERR_INVALID_RESPONSE;
    if (++uploads==1 && air_fault==1) return ESP_ERR_INVALID_CRC;
    s_cop_image=img;
    s_cop_loaded=true;
    return ESP_OK;
}
static int recover_locked(const char *why) { resets++; return ESP_OK; }
static int cop_finish_locked(bool rx,const char *why) { s_cop_loaded=false; return ESP_OK; }
static int cop_call_locked(const uint8_t *cmd,unsigned n,uint8_t *out,unsigned bytes,int timeout)
{
    if (bytes!=8) return ESP_FAIL;
    if (cmd[0]==3 && n==5) {
        int count=run_air(3,cmd+1,out);
        if (air_fault==2) out[5]^=1;
        return count==8 ? ESP_OK : ESP_FAIL;
    }
    if (cmd[0]!=1 || n!=2 || air_index>=8 ||
        cmd[1]!=(ring_base+air_index*MODES_FRAME)%232) return ESP_FAIL;
    unsigned i=air_index++;
    if (air_fault==3 && i==2) return ESP_FAIL;
    int count=run_air(1,fifo[i],out);
    if (air_fault==4 && i==2) out[0]^=1;
    return count==8 ? ESP_OK : ESP_FAIL;
}
static int lr20xx_read_reg32(uint32_t addr,uint32_t *value)
{
    *value=addr==0xf30028 ? 0x806140 : air_fault==5 ? 231 : 232;
    return ESP_OK;
}
static int lr20xx_read_rx_fifo(uint8_t *out,unsigned bytes)
{
    if (air_fault==6 || bytes>sizeof fifo) return ESP_FAIL;
    memcpy(out,fifo,bytes);
    return ESP_OK;
}
static bool ls_lora_hw_lock_wait(void) { return true; }
static void ls_lora_hw_unlock(void) {}
static int lr_busy(void) { return 1; }
#include "../../components/lakeshark/board/lr2021_air.inc"

LS_CASE(air_queue_verifies_commands_and_keeps_uncertain_frames)
{
    char *args[]={"lora","lrair","shadow"};
    LS_EQ_INT(air_command(3,args),0);
    LS_EQ_INT(air_request,1);
    ms.active=true;
    args[2]="on";
    LS_EQ_INT(air_command(3,args),1);
    ms.active=false;
    LS_EQ_INT(air_command(3,args),0);
    LS_EQ_INT(air_request,2);
    for (unsigned i=0;i<8;i++) {
        memset(fifo[i],i%2 ? 0x55 : 0,MODES_FRAME);
        fifo[i][27]=(uint8_t)i;
    }
    for (air_fault=0;air_fault<=6;air_fault++) {
        air_rx=(air_stats_t){.mode=2};
        uploads=resets=0;
        int result=air_start_locked();
        LS_EQ_INT(resets,air_fault==1);
        LS_EQ_INT(uploads,1+resets);
        if (air_fault==2) { LS_EQ_INT(result,ESP_ERR_INVALID_RESPONSE); continue; }
        LS_EQ_INT(result,ESP_OK);
        for (unsigned mode=1;mode<=2;mode++) {
            ring_base=224;
            air_index=0;
            air_rx=(air_stats_t){.mode=mode,.offset=ring_base};
            unsigned count=air_filter_locked(8);
            if (air_fault==6) { LS_CHECK(count>8 && air_rx.faults); continue; }
            LS_EQ_INT(air_rx.faults,air_fault==3);
            LS_EQ_INT(air_rx.copied,air_fault==5);
            if (air_fault==5) {
                LS_EQ_INT(air_rx.inspected,8);
                LS_EQ_INT(air_index,0);
            }
            LS_EQ_INT(air_rx.mismatch,air_fault==4);
            unsigned kept=0;
            for (unsigned i=0;i<8;i++) {
                bool reject=i%2==0 &&
                            !(air_fault==3 && i>=2) && !(air_fault==4 && i==2);
                if (mode==2 && reject) continue;
                LS_CHECK(!memcmp(ms.q+kept*MODES_FRAME,fifo[i],MODES_FRAME));
                kept++;
            }
            LS_EQ_INT(count,kept);
            LS_CHECK(air_rx.last_kept);
        }
        if (air_fault==5) {
            /* A bad echo or a reset after selecting the copy path must
             * retain every unverified candidate. */
            air_rx=(air_stats_t){.mode=2,.copied=true};
            air_fault=2;
            LS_EQ_INT(air_filter_locked(8),8);
            LS_EQ_INT(air_rx.mismatch,8);
            LS_CHECK(!memcmp(ms.q,fifo,sizeof fifo));
            air_fault=5;
            s_cop_loaded=false;
            LS_EQ_INT(air_filter_locked(8),8);
            LS_EQ_INT(air_rx.faults,1);
            LS_CHECK(!memcmp(ms.q,fifo,sizeof fifo));
        }
        if (!air_fault) {
            /* Ends in noise. Do not give that RSSI to a previous kept frame. */
            air_index=ring_base=0;
            air_rx=(air_stats_t){.mode=2};
            LS_EQ_INT(air_filter_locked(7),3);
            LS_CHECK(!air_rx.last_kept);
            air_index=ring_base=0;
            air_rx=(air_stats_t){.mode=2};
            LS_EQ_INT(air_filter_locked(1),0);
            LS_CHECK(!air_rx.last_kept);
        }
        LS_EQ_INT(air_restore_locked(true),ESP_OK);
        LS_CHECK(!s_cop_loaded);
    }
}
