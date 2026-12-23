/* Drive individual production worker turns with a register-level SPI fake.
   No tasks, hardware, or radio transmissions. */
#include "ls_test.h"
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "ls_nfc_suite.h"
#include "ls_mixrf.h"
#define LS_MIXRF_HOST 1
#define LS_BOARD_MIX_CC_CS 1
#define LS_BOARD_MIX_NRF_CS 2
#define LS_BOARD_MIX_NFC_CS 3
#define LS_BOARD_MIX_NRF_CE 4
#define LS_BOARD_MIX_CC_GDO0 5
#define LS_BOARD_SPI_MISO_GPIO 6
#define LS_SPI_RADIO 0
#define SPI_TRANS_USE_TXDATA 1
#define SPI_TRANS_USE_RXDATA 2
#define GPIO_MODE_INPUT_OUTPUT 1
#define GPIO_MODE_INPUT 0
#define GPIO_PULLUP_DISABLE 0
#define GPIO_PULLDOWN_DISABLE 0
#define GPIO_INTR_DISABLE 0
typedef struct { uint64_t pin_bit_mask;int mode,pull_up_en,pull_down_en,intr_type; } gpio_config_t;
typedef struct { unsigned flags,length;uint8_t tx_data[4],rx_data[4],*tx_buffer,*rx_buffer; } spi_transaction_t;
typedef void *spi_device_handle_t;
static int cs,reqas,fields;
#define deafened() ((regs[3][0x0e]&15)<5 || (regs[3][0x0e]>>4)<5 || (regs[3][0x0d]&3))
static bool mute_c8,quiet,external,collide,present,fail_cc,payload,workbench;
static uint8_t regs[4][64];
static int64_t clock_us,ack_at;
#define esp_timer_get_time() clock_us
#define esp_rom_delay_us(t) (clock_us+=(t))
#define vTaskDelay(t) (clock_us+=(t)*1000)
#define gpio_config(p) ((void)(p),ESP_OK)
#define gpio_set_direction(...) ((void)0)
#define gpio_get_level(p) 0
static void gpio_set_level(int pin,int level){if(pin<4)cs=level?0:pin;}
#define ls_spi_hold(dev) ESP_OK
#define ls_spi_remove(bus,dev) ESP_OK
static int add_device(void **out){*out=(void*)1;return ESP_OK;}
#define ls_spi_device(bus,p,m,h,q,d) add_device(d)
#define spi_device_release_bus(dev) ((void)0)
static esp_err_t spi_device_polling_transmit(spi_device_handle_t dev,spi_transaction_t *t)
{
    (void)dev;
    uint8_t *tx=t->flags?t->tx_data:t->tx_buffer,*rx=t->flags?t->rx_data:t->rx_buffer;
    uint8_t cmd=tx[0];
    memset(rx,0,t->length/8);
    if(cs==1){
        if(fail_cc)return ESP_FAIL;
        if(cmd==0xf5)rx[1]=13;
        else if(cmd==0xf4)rx[1]=0xc0;
        else if(cmd==0xf1)rx[1]=0x14;
        else if(cmd<0x30)regs[1][cmd]=tx[1];
    }else if(cs==2){
        if(cmd==0x61){for(unsigned j=1;j<t->length/8;j++)rx[j]=j;payload=false;}
        else if(cmd==0x17)rx[1]=!payload;
        else if(cmd==9)rx[1]=regs[2][5]%2;
        else if(cmd<32)rx[1]=regs[2][cmd];
        else if(cmd<64)regs[2][cmd&31]=tx[1];
    }else if(cs==3){
        /* As the keyboard's chip answers: "tx on" (0x20) is a frame going out,
           never just the field, and its own field switches the detector off. */
        if(cmd==0x71)rx[1]=0x10|(regs[3][2]&8?0:external?0x41:1);
        else if(cmd==0xc8){fields++;if(!mute_c8)regs[3][2]|=8;}
        else if(cmd==0xc6)reqas++;
        else if(cmd==0x5b)rx[1]=mute_c8?0:collide?4:2;
        /* At full gain it hears the tail of its own call and takes that for
           an answer with nothing in it, card or no card. */
        else if(cmd==0x5a)rx[1]=clock_us<ack_at?0:deafened()?0x3c:0x18;
        else if(cmd==0x5e)rx[1]=deafened()?0:2;
        else if(cmd==0x9f)rx[1]=4;
        else if(cmd==0x6d)rx[1]=0x90;
        else if(cmd==0x7f)rx[1]=0x2a;
        else if(cmd<64)regs[3][cmd]=tx[1];
        else if(cmd<128)rx[1]=regs[3][cmd&63];
    }
    return ESP_OK;
}
#define ls_keypad_present() present
#define ls_keypad_backlight_quiet(on) (quiet=(on))
#define ls_keypad_expander_update(a,b,c) ((void)(c),true)
#define ls_keypad_expander_read(reg,p) (*(p)=(reg)!=6,true)
#define ls_lora_port_blocks_keyboard() false
static struct {bool header;} port;
#define ls_lora_port() (&port)
#define ls_trail(...) ((void)0)
#define ESP_LOGW(tag,...) printf(__VA_ARGS__)
#define heap_caps_malloc(n,c) malloc(n)
#define heap_caps_free(p) free(p)
#define xTaskNotifyGive(h) ((void)0)
#define ulTaskNotifyTake(cl,t) ((void)(t))
#define xTaskCreatePinnedToCoreWithCaps(fn,...) ((void)fn,pdPASS)
#define ls_tx_protect(...) 1
#define RMT_CLK_SRC_DEFAULT 0
typedef void *rmt_channel_handle_t,*rmt_encoder_handle_t;
typedef struct {int gpio_num,clk_src,resolution_hz,mem_block_symbols,trans_queue_depth,intr_priority;} rmt_tx_channel_config_t;
typedef struct {int unused;} rmt_copy_encoder_config_t;
typedef struct {int loop_count;struct {int eot_level;} flags;} rmt_transmit_config_t;
#define rmt_new_tx_channel(a,b) ((void)(a),(void)(b),ESP_FAIL)
#define rmt_new_copy_encoder(a,b) ((void)(a),(void)(b),ESP_FAIL)
#define rmt_enable(c) ESP_FAIL
#define rmt_transmit(a,b,c,d,e) ((void)(e),ESP_FAIL)
#define rmt_tx_wait_all_done(a,b) ESP_FAIL
#define rmt_disable(c) ESP_OK
#define rmt_del_channel(c) ((void)0)
#define rmt_del_encoder(c) ((void)0)
void ls_cc_capture_stop(void){}
bool ls_cc_capture_start(void){return true;}
static bool feed;
bool ls_cc_capture_poll(uint32_t hz,uint32_t *c,uint32_t *o,void (*cb)(const int32_t *,unsigned))
{
    (void)hz;(void)c;(void)o;
    static const int32_t us[]={350,-1050,1050,-350};
    if(feed && cb)cb(us,4);
    return true;
}
bool ls_nfc_suite_busy(void){return workbench;}
void ls_nfc_suite_step(const ls_nfc_suite_io_t *io){(void)io;workbench=false;}
void ls_nfc_suite_stop(void){workbench=false;}
ls_nfc_tag_result_t ls_nfc_tag_once(const ls_nfc_suite_io_t *io,uint8_t *data,size_t cap,
    const uint8_t *src,size_t n,const uint8_t *uid,unsigned len,bool sdk)
{
    (void)io;(void)cap;(void)uid;(void)len;(void)sdk;
    if(n)memcpy(data,src,n);
    return (ls_nfc_tag_result_t){.uid_len=4,.writable=true,.capacity=144,.len=n,.kind=n?5:2};
}
/* The LR2021 on the same wires: a live stream that ends when it is asked to. */
static bool streaming,stubborn,held;
static int asks;
bool lr20xx_stream_source2_active(void){return streaming;}
bool ls_mesh_radio_hold(bool on){held=on;asks+=on;if(on && !stubborn)streaming=false;return on && !streaming;}
#include "../../components/lakeshark/board/ls_mixrf.c"

static worker_state_t w;
static void turn(void){clock_us+=10000;worker_turn(&w);}
static void reset_radio(void)
{
    w=(worker_state_t){0};
    memset(&live,0,sizeof(live));
    memset(regs,0,sizeof(regs));
    regs[2][3]=3;
    state=(ls_mixrf_status_t){0};
    want_card=want_nfc=automatic=workbench=fail_cc=external=collide=quiet=mute_c8=false;
    tx_active=tx_pending=tx_async=false;
    share.working=share.asked=share.said=streaming=stubborn=held=false;
    asks=0;
    fields=reqas=0;
    present=true;
    started=false;
    LS_CHECK(ls_mixrf_start());
    turn();
    LS_CHECK(state.ready && state.nrf && state.cc && state.nfc);
}
LS_CASE(three_live_radios_and_no_phantom_samples)
{
    reset_radio();
    ls_mixrf_spectrum_t spectrum;
    ls_mixrf_row_t row;
    ls_mixrf_nfc_point_t point;
    LS_CHECK(ls_mixrf_sweep(433000000,50000,33,(ls_mixrf_profile_t){false,203,9600}));
    LS_CHECK(ls_mixrf_scan(true));
    LS_CHECK(ls_mixrf_nfc_auto(true));
    external=true;
    turn();
    LS_CHECK(!ls_mixrf_spectrum(&spectrum) && !ls_mixrf_row(0,&row) && quiet);
    for(int i=0;i<66;i++)turn();
    LS_EQ_INT(fields,0);
    LS_CHECK(ls_mixrf_nfc_point(0,&point) && !point.card && point.level==1);
    LS_CHECK(ls_mixrf_spectrum(&spectrum) && spectrum.bins==33 && spectrum.ms);
    LS_EQ_INT(spectrum.dbm2[32],-212);
    LS_EQ_INT(regs[1][0x10],0x88);
    LS_CHECK(ls_mixrf_row(2,&row) && !ls_mixrf_row(3,&row));
    for(unsigned i=0;i<84;i++)LS_EQ_INT(row.hit[i],i%2);
    external=false;collide=true;turn();
    LS_EQ_INT(fields,1);LS_EQ_INT(reqas,0);
    collide=false;
    for(int i=0;i<110;i++)turn();
    LS_CHECK(reqas>=2 && state.card_present);
    ls_mixrf_stop();turn();
    LS_CHECK(!quiet && !state.scanning && !state.card_scanning && !state.receiving);
    LS_CHECK(!cc_dev && !nrf_dev && !nfc_dev);
    LS_CHECK(ls_mixrf_start() && !state.busy && !reprobe);
    LS_CHECK(ls_mixrf_receive(true,315000000));turn();
    LS_CHECK(quiet && cc_dev && state.receiving);
    ls_mixrf_stop();turn();
    LS_CHECK(ls_mixrf_spectrum(&spectrum) && ls_mixrf_row(0,&row));
}

/* The real keyboard's chip runs the "field on" command and never raises its
   end: the poll has to switch the field on by hand, and still give way to
   another reader. */
LS_CASE(cards_poll_when_the_field_command_never_reports)
{
    reset_radio();
    mute_c8=true;
    LS_CHECK(ls_mixrf_nfc_auto(true));
    for(int i=0;i<160;i++)turn();
    LS_CHECK(fields>=2 && reqas>=2);
    LS_CHECK(state.card_scanning && state.nfc_watching && state.card_present && state.card_polls>=2);
    LS_CHECK(!(regs[3][2]&8));                 /* the field is off between polls */
    const int asked=reqas;
    external=true;
    for(int i=0;i<110;i++)turn();
    LS_EQ_INT(reqas,asked);
    LS_CHECK(state.nfc_field && state.card_scanning);
    ls_mixrf_stop();turn();
}

LS_CASE(profile_limits_history_wrap_and_spi_recovery)
{
    reset_radio();
    ls_mixrf_profile_t profile={true,102,1200};
    LS_CHECK(!ls_mixrf_sweep(348000000,40000000,2,profile));
    LS_CHECK(!ls_mixrf_sweep(399900000,100000,2,profile));
    LS_CHECK(!ls_mixrf_sweep(315000000,UINT32_MAX,64,profile));
    LS_CHECK(!ls_mixrf_sweep(315000000,1,65,profile));
    LS_CHECK(!ls_mixrf_sweep(315000000,0,2,profile));
    LS_CHECK(!ls_mixrf_listen(315000000,true,(ls_mixrf_profile_t){true,100,1200}));
    LS_CHECK(ls_mixrf_listen(315000000,true,profile));
    turn();
    LS_EQ_INT(regs[1][2],13);
    LS_EQ_INT(regs[1][0x10],0xc5);
    LS_EQ_INT(regs[1][0x12],0);
    ls_mixrf_level_t first,last;
    for(int i=0;i<1400;i++)turn();
    LS_CHECK(ls_mixrf_level(0,&last) && ls_mixrf_level(127,&first));
    LS_CHECK(!ls_mixrf_level(128,&last));
    LS_EQ_INT(last.ms-first.ms,12700);
    fail_cc=true;
    for(int i=0;i<11;i++)turn();
    LS_CHECK(!quiet && !state.cc_owner && !state.receiving && !state.capturing);
    fail_cc=false;
    LS_CHECK(ls_mixrf_listen(433920000,true,(ls_mixrf_profile_t){false,406,38400}));
    turn();
    LS_EQ_INT(regs[1][0x10],0x4a);
    LS_EQ_INT(regs[1][0x12],0x30);
    present=false;turn();
    LS_CHECK(!quiet && !state.cc && !state.receive_requested);
    present=true;
    LS_CHECK(ls_mixrf_start());turn();
    LS_CHECK(state.cc && !state.busy && !state.capturing);
}
LS_CASE(packet_candidates_are_bounded_and_never_auto_acknowledged)
{
    reset_radio();
    LS_CHECK(!ls_mixrf_packets(126,1,32,true));
    LS_CHECK(!ls_mixrf_packets(76,0x1000000,32,true));
    LS_CHECK(!ls_mixrf_packets(76,1,0,true));
    LS_CHECK(!ls_mixrf_packets(76,1,33,true));
    LS_CHECK(ls_mixrf_packets(76,0xe7e7e7,32,true));
    payload=true;turn();
    ls_mixrf_packet_t p;
    LS_CHECK(ls_mixrf_packet(0,&p) && p.crc && p.len==32 && p.channel==76);
    LS_EQ_INT(p.data[31],32);
    LS_EQ_INT(regs[2][1],0);
    LS_EQ_INT(regs[2][0],15);
    LS_CHECK(ls_mixrf_packets(125,1,8,false));
    payload=true;turn();
    LS_EQ_INT(regs[2][0],3);
    LS_CHECK(ls_mixrf_packet(0,&p) && !p.crc && p.len==8);
    LS_CHECK(ls_mixrf_scan(true));turn();
    LS_EQ_INT(regs[2][2],0);
    LS_CHECK(!state.packets && state.scanning && !state.sweeps);
    LS_CHECK(ls_mixrf_packet(1,&p) && p.crc);
}
LS_CASE(full_burst_is_retained_for_one_protected_request)
{
    reset_radio();
    LS_CHECK(ls_mixrf_listen(433920000,true,(ls_mixrf_profile_t){true,203,9600}));
    turn();
    int32_t edges[700];
    for(int i=0;i<700;i++)edges[i]=i%2?-i:i+1;
    preview(edges,700);
    ls_mixrf_burst_t out;
    LS_CHECK(ls_mixrf_burst(&out) && out.total==700 && out.clipped && out.fsk);
    LS_EQ_INT(out.count,256);
    LS_EQ_INT(out.us[255],-255);
    LS_CHECK(!ls_mixrf_burst_send(42));
    LS_CHECK(ls_mixrf_burst_send(-10));
    LS_CHECK(!ls_mixrf_burst_send(-10));
    LS_EQ_INT(tx_count,700);
    LS_EQ_INT(tx_pulses[699],-699);
    LS_CHECK(tx_fsk && tx_mod.mdmcfg4==0x88);
    turn(); /* fake protection veto, never invokes RMT TX */
    LS_CHECK(!tx_active && !tx_pending && !tx_pulses && !quiet && !tx_ok);
    LS_CHECK(ls_mixrf_burst(&out) && out.total==700);
}
static bool take_suite(unsigned job);
/* What an SDK app gets: the same jobs under its own claim, and a reason. */
LS_CASE(an_app_owns_its_radios_and_takes_nobody_elses)
{
    reset_radio();
    const ls_mixrf_owner_t me=LS_MIXRF_OWNER_APP_2;
    const ls_mixrf_profile_t ook={false,650,3800};
    LS_EQ_INT(ls_mixrf_cc_start(me,433000000,50000,65,false,ook),LS_MIXRF_RANGE);
    LS_EQ_INT(ls_mixrf_cc_start(me,433920000,0,0,true,(ls_mixrf_profile_t){false,100,3800}),LS_MIXRF_RANGE);
    LS_EQ_INT(ls_mixrf_nrf_start(me,126,1,8,true),LS_MIXRF_RANGE);
    LS_CHECK(!state.cc_owner && !state.scan_owner && !state.nfc_owner);
    /* Pulses reach the preview an app reads, never REC's or lap_edges' queue. */
    LS_EQ_INT(ls_mixrf_cc_start(me,433920000,0,0,true,ook),LS_MIXRF_OK);
    LS_EQ_INT(ls_mixrf_nrf_start(me,0,0,0,false),LS_MIXRF_OK);
    LS_EQ_INT(ls_mixrf_nfc_start(me,true),LS_MIXRF_OK);
    feed=true;
    for(int i=0;i<110;i++)turn();
    feed=false;
    ls_mixrf_burst_t burst;ls_mixrf_level_t level;ls_mixrf_row_t row;ls_mixrf_nfc_point_t point;
    LS_CHECK(ls_mixrf_burst(&burst) && burst.count==4 && burst.hz==433920000 && burst.us[1]==-1050);
    LS_CHECK(ls_mixrf_level(0,&level) && ls_mixrf_row(0,&row) && ls_mixrf_nfc_point(0,&point));
    LS_CHECK(state.receiving && state.capturing && state.scanning && state.card_scanning && state.card_present);
    /* Nobody gets them: screen, REC, FIND, an edge session, the card pages. */
    LS_CHECK(!ls_mixrf_listen(315000000,true,ook) && strstr(state.status,"CC1101 in use by SDK app"));
    LS_CHECK(!ls_mixrf_scan(true) && !ls_mixrf_packets(76,1,8,true) && strstr(state.status,"nRF24 in use by SDK app"));
    LS_CHECK(!ls_mixrf_nfc_auto(true) && !ls_mixrf_nfc_watch(true) && !ls_mixrf_card_scan(true) && !ls_mixrf_tag_read());
    LS_CHECK(!ls_mixrf_receive_owned(LS_MIXRF_OWNER_REC,true,315000000) && !ls_mixrf_scan_owned(LS_MIXRF_OWNER_FIND,true));
    LS_CHECK(!ls_mixrf_receive_owned(LS_MIXRF_OWNER_APP,true,315000000) && !ls_mixrf_burst_send(-10));
    LS_CHECK(!ls_mixrf_suite_claim(0,take_suite) && !workbench);
    /* The MIXRF screen leaving, or turning a job off, stops only its own. */
    ls_mixrf_stop();
    ls_mixrf_nfc_auto(false);ls_mixrf_nfc_watch(false);ls_mixrf_scan(false);
    ls_mixrf_release(LS_MIXRF_OWNER_APP,LS_MIXRF_SUBGHZ|LS_MIXRF_24G|LS_MIXRF_NFC);
    ls_mixrf_release(LS_MIXRF_OWNER_NONE,LS_MIXRF_SUBGHZ|LS_MIXRF_24G|LS_MIXRF_NFC);
    turn();
    LS_CHECK(state.receiving && state.scanning && state.card_scanning && state.frequency==433920000);
    /* One radio at a time, or all of them. */
    ls_mixrf_release(me,LS_MIXRF_24G);turn();
    LS_CHECK(state.receiving && !state.scanning && state.card_scanning);
    LS_EQ_INT(ls_mixrf_cc_start(me,433000000,50000,8,false,ook),LS_MIXRF_OK);
    for(int i=0;i<20;i++)turn();
    ls_mixrf_spectrum_t spectrum;
    LS_CHECK(ls_mixrf_spectrum(&spectrum) && spectrum.bins==8 && state.sweeping);
    ls_mixrf_release(me,LS_MIXRF_SUBGHZ|LS_MIXRF_24G|LS_MIXRF_NFC);turn();
    LS_CHECK(!quiet && !state.receiving && !state.card_scanning && !state.nfc_watching && !nfc_dev && !cc_dev);
    /* The screen gets them back as before, and now the app is the one refused. */
    LS_CHECK(ls_mixrf_listen(315000000,true,ook) && ls_mixrf_scan(true) && ls_mixrf_nfc_auto(true));
    LS_EQ_INT(ls_mixrf_cc_start(me,433920000,0,0,true,ook),LS_MIXRF_BUSY);
    LS_EQ_INT(ls_mixrf_nrf_start(me,0,0,0,false),LS_MIXRF_BUSY);
    LS_EQ_INT(ls_mixrf_nfc_start(me,true),LS_MIXRF_BUSY);
    turn();
    LS_CHECK(state.cc_owner==LS_MIXRF_OWNER_MONITOR && state.frequency==315000000 && state.nfc_watching);
    ls_mixrf_stop();turn();
}
LS_CASE(an_app_hears_why_and_a_failed_radio_lets_go)
{
    reset_radio();
    const ls_mixrf_owner_t me=LS_MIXRF_OWNER_APP_2;
    const ls_mixrf_profile_t ook={false,650,3800};
    workbench=true;
    LS_EQ_INT(ls_mixrf_cc_start(me,433920000,0,0,false,ook),LS_MIXRF_BUSY);
    LS_EQ_INT(ls_mixrf_nfc_start(me,false),LS_MIXRF_BUSY);
    ls_mixrf_status_t s;ls_mixrf_snapshot(&s);
    LS_CHECK(s.nfc_suite);
    workbench=false;
    LS_CHECK(ls_mixrf_tag_read());                  /* the screen's tag job */
    LS_EQ_INT(ls_mixrf_nfc_start(me,true),LS_MIXRF_BUSY);
    turn();
    LS_EQ_INT(ls_mixrf_nfc_start(me,false),LS_MIXRF_OK);
    LS_EQ_INT(ls_mixrf_cc_start(me,433920000,0,0,false,ook),LS_MIXRF_OK);
    for(int i=0;i<4;i++)turn();
    LS_CHECK(state.nfc_watching && !state.card_scanning && !reqas);     /* field only: never transmits */
    fail_cc=true;
    for(int i=0;i<11;i++)turn();
    LS_CHECK(!state.cc_owner && state.nfc_owner==me && strstr(state.status,"failed"));
    fail_cc=false;
    regs[3][2]|=8;                                  /* its own field reads on: the detector gives up */
    turn();
    LS_CHECK(!state.nfc_owner && !want_nfc && !state.nfc_watching);
    state.cc=false;
    LS_EQ_INT(ls_mixrf_cc_start(me,433920000,0,0,false,ook),LS_MIXRF_ABSENT);
    state.cc=state.busy=true;
    LS_EQ_INT(ls_mixrf_cc_start(me,433920000,0,0,false,ook),LS_MIXRF_PROBING);
    state.ready=state.cc=false;
    LS_EQ_INT(ls_mixrf_cc_start(me,433920000,0,0,false,ook),LS_MIXRF_PROBING);
    state.ready=state.cc=true;state.busy=false;
    LS_EQ_INT(ls_mixrf_nrf_start(me,76,1,8,true),LS_MIXRF_OK);
    present=false;turn();                           /* keyboard pulled off */
    LS_CHECK(!state.cc_owner && !state.scan_owner && !state.nfc_owner && !want_nfc);
    present=true;
}
static bool take_suite(unsigned job){workbench=job!=0;return workbench;}
LS_CASE(only_screen_ownership_can_be_released_automatically)
{
    reset_radio();
    LS_CHECK(ls_mixrf_receive_owned(LS_MIXRF_OWNER_REC,true,433920000));
    LS_CHECK(ls_mixrf_scan_owned(LS_MIXRF_OWNER_FIND,true));
    LS_CHECK(!ls_mixrf_listen(433920000,true,(ls_mixrf_profile_t){true,406,9600}));
    LS_CHECK(strstr(state.status,"REC"));
    ls_mixrf_stop();turn();
    LS_CHECK(state.capturing && state.scanning);
    LS_CHECK(!ls_mixrf_suite_claim(1,take_suite));
    LS_CHECK(ls_mixrf_receive_owned(LS_MIXRF_OWNER_REC,false,0));
    LS_CHECK(ls_mixrf_scan_owned(LS_MIXRF_OWNER_FIND,false));
    LS_CHECK(ls_mixrf_scan(true) && ls_mixrf_receive(true,315000000));
    turn();
    LS_CHECK(ls_mixrf_suite_claim(1,take_suite));
    LS_CHECK(!ls_mixrf_scan(true) && !ls_mixrf_nfc_auto(true));
    turn();
    LS_CHECK(!quiet && !state.scanning && !state.receiving && !workbench);
}
LS_CASE(tag_job_copies_input_and_resumes_survey)
{
    reset_radio();
    uint8_t msg[]={0xd1,1,5,'T',2,'e','n','H','i'};
    LS_CHECK(ls_mixrf_scan(true) && ls_mixrf_nfc_auto(true));
    turn();
    LS_CHECK(!ls_mixrf_tag_write(msg,sizeof(msg)));
    LS_CHECK(ls_mixrf_tag_read() && state.tag_busy && !ls_mixrf_tag_read());
    turn();
    ls_mixrf_tag_t out;
    LS_CHECK(ls_mixrf_tag(&out) && out.writable && !state.tag_busy);
    LS_CHECK(!ls_mixrf_tag_write(msg,4));
    LS_CHECK(ls_mixrf_tag_write(msg,sizeof(msg)));
    msg[8]='o';
    turn();turn();
    LS_CHECK(ls_mixrf_tag(&out) && out.ndef[8]=='i' && state.scanning && state.nfc_watching);
    ls_mixrf_stop();turn();
    LS_CHECK(ls_mixrf_tag(&out) && !state.nfc_watching);
    printf("PSRAM history bytes %zu, burst %zu, spectrum %zu, level %zu, row %zu, packet %zu, point %zu, tag %zu\n",
      sizeof(live),sizeof(live.us),sizeof(live.spectrum),sizeof(live.level),sizeof(live.row),
      sizeof(live.packet),sizeof(live.nfc_point),sizeof(live.tag));
}

/* FM listening on the LR2021 holds the wires for as long as it runs: the
   probe used to wait for it for ever, and every radio read as missing. */
LS_CASE(a_live_lr2021_stream_gives_way_and_gets_the_wires_back)
{
    reset_radio();
    turn();
    LS_CHECK(!held && !share.working);
    streaming=true;
    state.cc=state.nrf=state.nfc=false;
    LS_CHECK(ls_mixrf_probe());
    turn();
    LS_CHECK(held && asks==1 && !state.cc && strstr(state.status,"LR2021"));
    turn();
    LS_CHECK(state.cc && state.nrf && state.nfc && held);
    turn();
    LS_CHECK(!held);
    /* one that will not stop: nothing is sent to a chip, and stopping gives up the claim */
    streaming=stubborn=true;asks=0;
    LS_CHECK(ls_mixrf_receive(true,433920000));
    for(int i=0;i<5;i++)turn();
    LS_CHECK(held && asks==1 && !state.receiving && !w.running);
    ls_mixrf_stop();turn();
    LS_CHECK(!held && !state.receive_requested);
    /* one that starts later was asked for later */
    streaming=stubborn=false;asks=0;
    LS_CHECK(ls_mixrf_receive(true,433920000));
    for(int i=0;i<20;i++)turn();
    LS_CHECK(state.receiving && !held);
    const uint32_t before=state.samples;
    streaming=true;
    for(int i=0;i<20;i++)turn();
    LS_CHECK(!asks && state.samples==before);
    streaming=false;
    for(int i=0;i<20;i++)turn();
    LS_CHECK(state.samples>before);
    ls_mixrf_stop();turn();
}

static int command(char *cmd,char *value)
{
    char *args[]={"mixrf",cmd,value};
    int result=ls_mixrf_console(value?3:2,args);
    turn();
    return result;
}
LS_CASE(console_commands_match_the_board_checklist)
{
    reset_radio();
    LS_EQ_INT(command("probe",NULL),0);
    LS_EQ_INT(command("start",NULL),0);
    LS_EQ_INT(command("sweep",NULL),0);
    LS_EQ_INT(command("scan","on"),0);
    LS_EQ_INT(command("auto","on"),0);
    for(int i=0;i<50;i++)turn();
    LS_EQ_INT(command("cc","315"),0);
    LS_CHECK(quiet && state.frequency==315000000);
    LS_EQ_INT(command("cc","on"),0);
    LS_EQ_INT(command("ook",NULL),0);
    LS_EQ_INT(command("fsk",NULL),0);
    LS_EQ_INT(command("packets","crc"),0);
    LS_EQ_INT(command("packets","raw"),0);
    LS_EQ_INT(command("cards","on"),0);
    LS_EQ_INT(command("nfc","on"),0);
    LS_EQ_INT(command("read",NULL),0);
    LS_EQ_INT(command("write","Hi"),0);
    LS_EQ_INT(command("data",NULL),0);
    LS_EQ_INT(command("status",NULL),0);
    LS_EQ_INT(command("stop",NULL),0);
    LS_CHECK(!quiet && !state.scanning && !state.card_scanning && !state.receiving);
    char script[]="c1,w1,0281,4200",bad[]="02x1",*raw[]={"mixrf","spi","nfc",script};
    LS_EQ_INT(ls_mixrf_console(4,raw),0);
    LS_CHECK(regs[3][2]==0x81 && !state.busy);
    raw[3]=bad;
    LS_EQ_INT(ls_mixrf_console(4,raw),1);
    LS_CHECK(!state.busy);
}

LS_CASE(page_write_waits_for_eeprom_but_poll_window_stays_short)
{
    reset_radio();
    uint8_t cmd[8]={0xa2,4},rx[4];
    unsigned bits;
    LS_CHECK(suite_begin());        /* as a tag read starts */
    ack_at=clock_us+10000;
    LS_EQ_INT(suite_exchange(cmd,64,rx,4,&bits,false),0);
    LS_CHECK((regs[3][0x10]*256+regs[3][0x11])*64>=135600);
    ack_at=0;
    cmd[0]=0x26;
    LS_EQ_INT(suite_exchange(cmd,7,rx,4,&bits,false),0);
    LS_EQ_INT(regs[3][0x10]*256+regs[3][0x11],200);
    nfc_watch_stop();
}
