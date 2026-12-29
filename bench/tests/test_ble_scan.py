"""Execute production host-queue scan reconciliation with a fake GAP controller."""
import os
import unittest
from pathlib import Path
from test_audio_reinit import ROOT, body, run_c

NIMBLE = Path(os.environ.get('LS_IDF', 'C:/esp/v5.5.4/esp-idf')) / 'components/bt/host/nimble/nimble/nimble'


def source_of(name):
    return (ROOT / name).read_text()


class BleScanTest(unittest.TestCase):
    def test_start_connection_restart_backoff_and_stop(self):
        source = (ROOT / 'main/ble_link.c').read_text()
        harness = r'''
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define MYNEWT_VAL(x) 1
#define BLE_HS_ENOTSUP 55
static bool s_scan_coded,s_ext_rejected;
static bool s_c6_inhibit;
static volatile bool s_quiet;
static uint64_t s_le_features;
#include "BLE_SCAN_HEADER"
struct ble_gap_event {int type;};
struct ble_npl_event {int unused;};
struct ble_gap_disc_params {int passive,itvl,window,filter_duplicates;};
enum {BLE_HS_CONN_HANDLE_NONE=65535,BLE_LINK_OFF=0,BLE_LINK_SYNCING,BLE_LINK_SCANNING,BLE_LINK_CONNECTING,BLE_LINK_DISCOVERING,BLE_LINK_READY,BLE_OWN_ADDR_PUBLIC,BLE_HS_FOREVER=-1,BLE_HS_EALREADY=10};
#define ESP_LOGI(...) ((void)0)
#define ESP_LOGW(...) ((void)0)
static struct ble_npl_event s_scan_event;
static bool s_disconnect_requested,s_cancel_connect_requested;
static bool s_scan_event_ready=true,s_run=true,s_passive,s_scanning,s_scan_connected,s_scan_failed,active,synced=true,queued;
static int s_conn=BLE_HS_CONN_HANDLE_NONE,s_state=BLE_LINK_SYNCING,starts,cancels,fail;
static int64_t s_rescan_at_us,now;
static struct {int listener_count; char chains[4];int64_t chain_quarantine;} s_adverts={3};
static ble_scan_mode_t s_scan_mode;
static bool s_hid_scan_mode,s_sdk_peripheral,s_radio_hold;
static struct ble_gap_disc_params params;
static bool ble_hs_synced(void){return synced;}
static int64_t esp_timer_get_time(void){return now;}
static bool ble_gap_disc_active(void){return active;}
static bool ble_hid_head_blocked(void){return false;}
static bool ble_hid_scan_wanted(void){return false;}
static bool ble_hid_discovery_active(void){return false;}
static bool display_ctl_off(void){return false;}
static int ble_gap_conn_active(void){return 0;}
static int ble_gap_disc_cancel(void){cancels++;active=false;return 0;}
#define BLE_ERR_REM_USER_CONN_TERM 0
static void ble_gap_terminate(int conn,int why){(void)conn;(void)why;}
static void ble_gap_conn_cancel(void){}
static int gap_event(struct ble_gap_event*e,void*p){(void)e;(void)p;return 0;}
static int ble_gap_disc(int addr,int duration,struct ble_gap_disc_params*p,int(*cb)(struct ble_gap_event*,void*),void*arg){
 (void)addr;(void)duration;(void)cb;(void)arg;starts++;params=*p;if(fail)return fail;active=true;return 0;
}
struct ble_gap_ext_disc_params {uint16_t itvl,window;bool passive;};
static int ext_starts,ext_fail;static bool legacy_mode;
static void ble_link_legacy_scan(bool legacy){legacy_mode=legacy;}
static int ble_gap_ext_disc(int own,int duration,int period,int dup,int filter,int limited,
 const struct ble_gap_ext_disc_params *one,const struct ble_gap_ext_disc_params *coded,
 int(*cb)(struct ble_gap_event*,void*),void *arg){
 (void)own;(void)cb;(void)arg;ext_starts++;
 if(duration || period || dup || filter || limited || !coded || !coded->passive || one->itvl!=(one->passive?160:48) ||
    one->window!=24 || coded->window!=24)__builtin_trap();
 if(ext_fail)return ext_fail;active=true;return 0;
}
static void* nimble_port_get_dflt_eventq(void){return NULL;}
static void ble_npl_eventq_put(void*q,struct ble_npl_event*e){(void)q;(void)e;queued=true;}
''' + body(source, 'static void scan_refresh(') + '\n' + body(source, 'static void start_scan(void)\n{') + r'''
static void pump(void){if(queued){queued=false;scan_refresh(&s_scan_event);}}
#define CHECK(x) do {if(!(x)){fprintf(stderr,"line %d: %s\n",__LINE__,#x);return 1;}}while(0)
int main(void){
 start_scan();start_scan();CHECK(queued && !starts);pump();CHECK(starts==1 && active && !params.passive && s_state==BLE_LINK_SCANNING);
 start_scan();pump();CHECK(starts==1);
 s_state=BLE_LINK_CONNECTING;start_scan();pump();CHECK(!active && cancels==1);
 s_conn=1;s_state=BLE_LINK_DISCOVERING;start_scan();pump();CHECK(active && s_scan_connected && s_scanning && s_state==BLE_LINK_DISCOVERING);
 CHECK(params.passive && params.itvl==160 && params.window==48 && !params.filter_duplicates);
 s_state=BLE_LINK_READY;start_scan();pump();CHECK(s_state==BLE_LINK_READY && starts==2);
 active=false;start_scan();pump();CHECK(active && s_state==BLE_LINK_READY && starts==3);
 active=false;fail=5;start_scan();pump();CHECK(!active && !s_scanning && s_scan_failed && s_state==BLE_LINK_READY);
 fail=0;start_scan();pump();CHECK(active && s_scanning && !s_scan_failed && starts==5);
 s_conn=BLE_HS_CONN_HANDLE_NONE;s_state=BLE_LINK_SCANNING;s_rescan_at_us=100;now=50;start_scan();pump();CHECK(params.passive && !s_scan_connected && starts==5);
 now=100;start_scan();pump();CHECK(!s_rescan_at_us && active && !params.passive && starts==6 && cancels==2);
 s_run=false;start_scan();pump();CHECK(!active && !s_scanning);
 s_run=true;s_conn=1;s_state=BLE_LINK_READY;s_adverts.listener_count=0;start_scan();pump();CHECK(!active);
 synced=false;s_adverts.listener_count=3;start_scan();pump();CHECK(!active);
 synced=true;s_le_features=0x1800;start_scan();pump();CHECK(active && s_scan_coded && !legacy_mode && ext_starts==1);
 active=false;ext_fail=5;start_scan();pump();CHECK(active && !s_scan_coded && legacy_mode && s_ext_rejected && ext_starts==2);
 active=false;ext_fail=0;start_scan();pump();CHECK(active && !s_scan_coded && ext_starts==2);
 s_ext_rejected=false;s_le_features=0x1000;active=false;start_scan();pump();CHECK(active && !s_scan_coded && ext_starts==2);
 s_le_features=0x1800;s_conn=BLE_HS_CONN_HANDLE_NONE;s_state=BLE_LINK_SCANNING;
 start_scan();pump();CHECK(active && s_scan_coded && ext_starts==3);
 /* LAKE TV plays (ble_link_quiet): the head search stops, a passive scan
    stays only while an observer wants one, and quiet off searches again. */
 s_quiet=true;s_adverts.listener_count=0;start_scan();pump();CHECK(!active && !s_scanning);
 s_adverts.listener_count=3;start_scan();pump();CHECK(active && ext_starts==4);
 s_quiet=false;start_scan();pump();CHECK(active && s_scan_coded && ext_starts==5);
 return 0;
}
'''
        harness = harness.replace('BLE_SCAN_HEADER', (ROOT / 'main/ble_link_scan.h').as_posix())
        run_c(harness)

    def test_legacy_reports_in_extended_host_preserve_descriptor(self):
        source = (ROOT / 'main/ble_link.c').read_text()
        harness = r'''
#include <stdint.h>
#include <string.h>
#define MYNEWT_VAL(x) 1
#define BLE_HCI_ADV_LEGACY_MASK 16
#define BLE_HCI_ADV_SCAN_RSP_MASK 8
#define BLE_HCI_ADV_RPT_EVTYPE_SCAN_RSP 4
#define BLE_GAP_EXT_ADV_DATA_STATUS_COMPLETE 0
struct addr {uint8_t type,val[6];};
struct ble_gap_disc_desc {uint8_t event_type;struct addr addr;int8_t rssi;uint8_t length_data;const uint8_t *data;};
struct ble_gap_ext_disc_desc {uint8_t props,data_status,legacy_event_type;struct addr addr;int8_t rssi;const uint8_t *data;uint16_t length_data;};
static struct ble_gap_ext_disc_desc got;
void ble_gap_rx_ext_adv_report(struct ble_gap_ext_disc_desc *d){got=*d;}
''' + body(source, 'void __wrap_ble_gap_rx_adv_report(') + r'''
int main(void){
 uint8_t data[]={2,1,6};
 struct ble_gap_disc_desc d={.event_type=4,.addr={1,{1,2,3,4,5,6}},.rssi=-55,.length_data=3,.data=data};
 __wrap_ble_gap_rx_adv_report(&d);
 return got.props!=24 || got.rssi!=-55 || got.length_data!=3 || got.data!=data ||
        got.legacy_event_type!=4 || got.data_status || memcmp(&got.addr,&d.addr,sizeof(d.addr));
}
'''
        run_c(harness)

    @unittest.skipUnless(NIMBLE.is_dir(), 'no IDF here')
    def test_a_legacy_advert_from_the_c6_arrives_with_address_and_signal(self):
        """The bytes as the C6 sends them, through both of our linker guards and NimBLE's own reader."""
        guard = (ROOT / 'main/ble_hci_rx_guard.c').read_text()
        reader = (NIMBLE / 'host/src/ble_hs_hci_evt.c').read_text()
        packet = (NIMBLE / 'include/nimble/hci_common.h').read_text()
        structs = packet[packet.index('struct adv_report {'):packet.index('#define BLE_HCI_LE_SUBEV_CONN_UPD_COMPLETE')]
        harness = r'''
#include <assert.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
typedef int esp_err_t;
enum {ESP_OK,ESP_ERR_INVALID_STATE=0x103,ESP_ERR_INVALID_ARG=0x102};
static int64_t now;
static int64_t esp_timer_get_time(void){return now;}
#define MYNEWT_VAL(x) VAL_##x
#define VAL_BLE_EXT_ADV 1
#define VAL_BLE_QUEUE_CONG_CHECK 0
#define VAL_BLE_HOST_BASED_PRIVACY 0
#define BLE_HCI_ADV_LEGACY_MASK 16
#define BLE_HCI_ADV_SCAN_RSP_MASK 8
#define BLE_HCI_ADV_RPT_EVTYPE_SCAN_RSP 4
#define BLE_GAP_EXT_ADV_DATA_STATUS_COMPLETE 0
#define BLE_HCI_LE_ADV_RPT_NUM_RPTS_MIN 1
#define BLE_HCI_LE_ADV_RPT_NUM_RPTS_MAX 0x19
#define BLE_HS_ECONTROLLER 12
#define BLE_HS_EBADDATA 10
#define BLE_DEV_ADDR_LEN 6
typedef struct {uint8_t type,val[6];} ble_addr_t;
#define BLE_ADDR_ANY (&(ble_addr_t){0})
struct ble_gap_disc_desc {uint8_t event_type,length_data;ble_addr_t addr;int8_t rssi;const uint8_t *data;ble_addr_t direct_addr;};
struct ble_gap_ext_disc_desc {uint8_t props,data_status,legacy_event_type;ble_addr_t addr;int8_t rssi;const uint8_t *data;uint16_t length_data;};
static struct ble_gap_ext_disc_desc got[4];
static int seen;
void ble_gap_rx_ext_adv_report(struct ble_gap_ext_disc_desc *d){got[seen++]=*d;}
''' + structs + body(source_of('main/ble_link.c'), 'void __wrap_ble_gap_rx_adv_report(') + r'''
#define ble_gap_rx_adv_report __wrap_ble_gap_rx_adv_report
static int ''' + body(reader, 'ble_hs_hci_evt_le_adv_rpt_first_pass(const') + '\nstatic int ' + body(
            reader, 'ble_hs_hci_evt_le_adv_rpt(uint8_t') + r'''
static int full;
int __real_hci_rx_handler(uint8_t *b,size_t n){return full?-1:ble_hs_hci_evt_le_adv_rpt(b[3],b+3,n-3);}
''' + ''.join('static atomic_%s %s;\n' % v for v in (('bool', 's_ready'), ('uint_least32_t', 's_early'), ('uint_least32_t', 's_adv_drops'))) + r'''
static int64_t s_adv_retry_us;
''' + body(guard, 'int __wrap_hci_rx_handler(') + r'''
int main(void){
 /* two reports: a connectable advert at -61 dBm, a scan answer without data at -90 */
 uint8_t p[]={4,0x3e,26, 2,2, 0,1,0x11,0x22,0x33,0x44,0x55,0xC6,4, 3,9,'A','B', 0xC3,
              4,0,1,2,3,4,5,6,0, 0xA6};
 p[2]=sizeof(p)-3;
 assert(__wrap_hci_rx_handler(p,sizeof(p))==ESP_ERR_INVALID_STATE && s_early==1 && !seen);
 s_ready=true;
 assert(__wrap_hci_rx_handler(p,sizeof(p))==ESP_OK && seen==2);
 assert(got[0].legacy_event_type==0 && got[0].props==16 && got[0].addr.type==1 && got[0].rssi==-61);
 assert(!memcmp(got[0].addr.val,(uint8_t[]){0x11,0x22,0x33,0x44,0x55,0xC6},6));
 assert(got[0].length_data==4 && !memcmp(got[0].data,"\3\11AB",4));
 assert(got[1].legacy_event_type==4 && got[1].props==24 && got[1].addr.type==0 && got[1].rssi==-90);
 assert(got[1].addr.val[0]==1 && got[1].addr.val[5]==6 && !got[1].length_data);
 assert(__wrap_hci_rx_handler(p,sizeof(p)-1)==ESP_ERR_INVALID_ARG && seen==2);   /* cut short */
 full=1;assert(__wrap_hci_rx_handler(p,sizeof(p)) && s_adv_drops==1);
 full=0;assert(!__wrap_hci_rx_handler(p,sizeof(p)) && seen==2 && s_adv_drops==2);  /* the pause */
 now=100001;assert(!__wrap_hci_rx_handler(p,sizeof(p)) && seen==4);
 return 0;
}
'''
        run_c(harness)

    def test_sweep_lease_survives_primary_stop_and_allows_link_upgrade(self):
        source = (ROOT / 'main/ble_link.c').read_text()
        harness = r'''
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define MYNEWT_VAL(x) 1
#define BLE_HS_ENOTSUP 55
static bool s_scan_coded,s_ext_rejected;
static bool s_c6_inhibit;
static volatile bool s_quiet;
static uint64_t s_le_features;
#include "BLE_SCAN_HEADER"
#include "BLE_CORE_HEADER"
typedef int esp_err_t;
enum {ESP_OK,ESP_FAIL,ESP_ERR_INVALID_STATE,ESP_ERR_NO_MEM,BLE_HS_CONN_HANDLE_NONE=65535,BLE_ERR_REM_USER_CONN_TERM,BLE_OWN_ADDR_PUBLIC,BLE_HS_FOREVER=-1,BLE_HS_EALREADY=10,ESP_ERR_NOT_SUPPORTED=11};
static bool s_fitted=true;static bool ls_board_hw_c6_fitted(void){return s_fitted;}
#define portENTER_CRITICAL(p) (++locked)
#define portEXIT_CRITICAL(p) (--locked)
#define ESP_LOGI(...) ((void)0)
#define ESP_LOGW(...) ((void)0)
#define ESP_LOGE(...) ((void)0)
struct ble_gap_event {int type;};
struct ble_npl_event {int unused;};
struct ble_gap_disc_params {int passive,itvl,window,filter_duplicates;};
static struct ble_npl_event s_scan_event;
static bool s_scan_event_ready=true,queued,active,s_radio_hold;
static int locked,s_start_mux,s_conn=BLE_HS_CONN_HANDLE_NONE;
static ble_scan_mode_t s_scan_mode;
static ble_link_state_t s_state;
static bool s_hid_scan_mode,s_sdk_peripheral,s_hid_observer,s_sdk_observer;
static bool s_starting,s_primary,s_sweep_observer,s_rid_observer,s_find_observer,s_run,s_passive,s_scanning,s_scan_connected,s_scan_failed;
static bool s_disconnect_requested,s_cancel_connect_requested,s_stack_up=true;
static int64_t s_rescan_at_us;
static int s_backoff_ms;
static struct {int listener_count; char chains[4];int64_t chain_quarantine;} s_adverts={3};
static int starts,refreshes,terminates,cancels,connect_cancels,fail;
static bool ble_hs_synced(void){return true;}
static int64_t esp_timer_get_time(void){return 1000;}
static bool ble_gap_disc_active(void){return active;}
static bool ble_hid_head_blocked(void){return false;}
static bool ble_hid_scan_wanted(void){return false;}
static bool ble_hid_discovery_active(void){return false;}
static bool display_ctl_off(void){return false;}
static int ble_gap_conn_active(void){return 0;}
static void ble_gap_terminate(int conn,int why){(void)conn;(void)why;if(locked)__builtin_trap();terminates++;s_conn=BLE_HS_CONN_HANDLE_NONE;}
static void ble_gap_conn_cancel(void){if(locked)__builtin_trap();connect_cancels++;}
static int ble_gap_disc_cancel(void){if(locked)__builtin_trap();cancels++;active=false;return 0;}
static void ble_hid_reset(void){}
static void ls_lap_peripheral_host_reset(void){}
static int gap_event(struct ble_gap_event*e,void*p){(void)e;(void)p;return 0;}
static int ble_gap_disc(int addr,int duration,struct ble_gap_disc_params*p,int(*cb)(struct ble_gap_event*,void*),void*arg){
 (void)addr;(void)duration;(void)p;(void)cb;(void)arg;if(locked)__builtin_trap();active=true;return 0;
}
struct ble_gap_ext_disc_params {uint16_t itvl,window;bool passive;};
static int ext_starts,ext_fail;static bool legacy_mode;
static void ble_link_legacy_scan(bool legacy){legacy_mode=legacy;}
static int ble_gap_ext_disc(int own,int duration,int period,int dup,int filter,int limited,
 const struct ble_gap_ext_disc_params *one,const struct ble_gap_ext_disc_params *coded,
 int(*cb)(struct ble_gap_event*,void*),void *arg){
 (void)own;(void)cb;(void)arg;ext_starts++;
 if(duration || period || dup || filter || limited || !coded || !coded->passive || one->itvl!=(one->passive?160:48) ||
    one->window!=24 || coded->window!=24)__builtin_trap();
 if(ext_fail)return ext_fail;active=true;return 0;
}
static void* nimble_port_get_dflt_eventq(void){return NULL;}
static void ble_npl_eventq_put(void*q,struct ble_npl_event*e){(void)q;(void)e;if(locked)__builtin_trap();queued=true;refreshes++;}
static bool workers_start(void){return !fail;}
ble_link_state_t ble_link_state_step(ble_link_state_t state,ble_link_event_t event){(void)state;(void)event;return BLE_LINK_SCANNING;}
static void start_scan(void);
''' + body(source, 'static void scan_refresh(') + '\n' + body(source, 'static void start_scan(void)\n{') + '\nstatic int link_start(void){starts++;\n' + body(source, 'if (s_stack_up) {') + '\nreturn ESP_FAIL;}\n' + body(source, 'static void on_reset(') + '\n' + body(source, 'void ble_link_rescan(void)') + '\n' + body(source, 'static void stop_mode(') + '\n' + body(source, 'void ble_link_stop(void)') + '\n' + body(source, 'static esp_err_t start_mode(') + '\n' + body(source, 'esp_err_t ble_link_start(void)') + '\n' + body(source, 'esp_err_t ble_link_sweep_observer(') + '\n' + body(source, 'esp_err_t ble_link_find_observer(') + '\n' + body(source, 'esp_err_t ble_link_rid_observer(') + '\nstatic int late_connect(int handle){struct {struct {int conn_handle;} connect;} report={{handle}},*event=&report;\n' + body(source, 'if (!s_run || s_passive) {') + '\nreturn 1;}\n' + r'''
static void pump(void){if(queued){queued=false;scan_refresh(&s_scan_event);}}
#define CHECK(x) do {if(!(x)){fprintf(stderr,"line %d: %s\n",__LINE__,#x);return 1;}}while(0)
int main(void){
 s_fitted=false;CHECK(ble_link_start()==ESP_ERR_NOT_SUPPORTED && !starts && !s_run);s_fitted=true;
 CHECK(ble_link_sweep_observer(true)==ESP_OK && s_sweep_observer && s_passive && starts==1);pump();
 CHECK(s_scan_mode==BLE_SCAN_OBSERVER);
 CHECK(ble_link_start()==ESP_OK && s_primary && !s_passive && starts==1);pump();
 CHECK(s_scan_mode==BLE_SCAN_HEAD);
 s_state=BLE_LINK_CONNECTING;ble_link_stop();CHECK(s_run && s_passive && !s_primary && !connect_cancels);pump();
 CHECK(connect_cancels==1 && s_state==BLE_LINK_SCANNING && s_scan_mode==BLE_SCAN_OBSERVER);
 CHECK(ble_link_start()==ESP_OK && s_primary && !s_passive && starts==1);pump();
 s_conn=1;CHECK(ble_link_sweep_observer(false)==ESP_OK && s_run && s_primary && !terminates);
 CHECK(ble_link_sweep_observer(true)==ESP_OK);pump();ble_link_stop();CHECK(s_run && s_passive && !terminates);pump();
 CHECK(terminates==1 && s_scan_mode==BLE_SCAN_OBSERVER);
 CHECK(ble_link_sweep_observer(false)==ESP_OK && !s_run);pump();CHECK(!active && s_state==BLE_LINK_OFF);
 on_reset(7);CHECK(s_state==BLE_LINK_OFF);
 fail=1;CHECK(ble_link_start()==ESP_ERR_NO_MEM && !s_primary && !s_starting && !s_run && s_state==BLE_LINK_OFF);
 /* an observer does without the head's workers; a head beside it does not, and leaves it running */
 CHECK(ble_link_sweep_observer(true)==ESP_OK && ble_link_start()==ESP_ERR_NO_MEM && !s_primary && s_run && s_passive && s_sweep_observer);
 CHECK(ble_link_sweep_observer(false)==ESP_OK && !s_run);pump();
 fail=0;CHECK(ble_link_sweep_observer(true)==ESP_OK && s_run && s_passive && !s_primary);pump();
 on_reset(7);CHECK(s_state==BLE_LINK_SYNCING);active=false;start_scan();pump();CHECK(active);
 CHECK(late_connect(2)==0 && terminates==2);pump();
 CHECK(ble_link_start()==ESP_OK && !s_passive);pump();CHECK(ble_link_sweep_observer(false)==ESP_OK && s_run);
 ble_link_stop();pump();CHECK(!s_run && !locked && refreshes>=4 && !active);
 /* a passive primary owner (LINK's survey had one; start_mode keeps the state) */
 CHECK(start_mode(true,false)==ESP_OK && s_primary && s_passive);pump();
 CHECK(ble_link_start()==ESP_ERR_INVALID_STATE && s_primary && s_passive);
 ble_link_stop();pump();CHECK(!s_run);
 CHECK(ble_link_rid_observer(true)==ESP_OK && s_rid_observer && s_passive);pump();
 CHECK(ble_link_sweep_observer(true)==ESP_OK && ble_link_start()==ESP_OK);pump();
 s_conn=3;int before=terminates;
 CHECK(ble_link_find_observer(true)==ESP_OK && s_find_observer);pump();
 CHECK(terminates==before && s_conn==3);
 CHECK(ble_link_find_observer(true)==ESP_OK);pump();CHECK(terminates==before && s_conn==3);
 CHECK(ble_link_find_observer(false)==ESP_OK && !s_find_observer);pump();CHECK(terminates==before && s_conn==3);
 CHECK(ble_link_rid_observer(false)==ESP_OK && s_run && s_sweep_observer && s_primary && !s_rid_observer);
 pump();CHECK(terminates==before && s_conn==3);
 CHECK(ble_link_rid_observer(true)==ESP_OK);pump();
 CHECK(ble_link_sweep_observer(false)==ESP_OK && s_run && s_rid_observer && s_primary);
 ble_link_stop();pump();CHECK(s_run && s_rid_observer && !s_primary && s_passive && terminates==before+1);
 CHECK(ble_link_rid_observer(false)==ESP_OK);pump();CHECK(!s_run && !active);
 fail=0;CHECK(ble_link_rid_observer(true)==ESP_OK && s_rid_observer);pump();
 CHECK(ble_link_rid_observer(false)==ESP_OK);pump();CHECK(!s_run && !locked);
 return 0;
}
'''
        harness = harness.replace('BLE_SCAN_HEADER', (ROOT / 'main/ble_link_scan.h').as_posix())
        harness = harness.replace('BLE_CORE_HEADER', (ROOT / 'main/ble_link_core.h').as_posix())
        run_c(harness)

    def test_workers_end_when_nobody_needs_them(self):
        """The two for a head go five seconds after it, ble_adverts five seconds after the last user;
        never while a start is under way, and a short pause between two apps does not end them."""
        source = (ROOT / 'main/ble_link.c').read_text(encoding='utf-8')
        run_c(r'''
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
typedef void *TaskHandle_t;
static int s_start_mux,locked;
static bool s_run,s_passive,s_starting;
static int64_t now=1;
static int64_t esp_timer_get_time(void){return now;}
#define portENTER_CRITICAL(m) ((void)(m),locked++)
#define portEXIT_CRITICAL(m) ((void)(m),locked--)
#define WORKER_LINGER_US 5000000
''' + body(source, 'static bool worker_ends(TaskHandle_t *self, bool head, int64_t *off_since)\n{') + r'''
static TaskHandle_t adv,cmd;static int64_t a0,c0;static int made,gone;
static void start(bool passive){s_passive=passive;s_run=true;if(!adv){adv=&adv;a0=0;made++;}if(!passive && !cmd){cmd=&cmd;c0=0;made++;}}
static void run(int ms){for(;ms>0;ms-=20){now+=20000;
  if(adv && worker_ends(&adv,false,&a0))gone++;
  if(cmd && worker_ends(&cmd,true,&c0))gone++;}}
#define CHECK(x) do {if(!(x) || locked){fprintf(stderr,"line %d: %s\\n",__LINE__,#x);return 1;}}while(0)
int main(void){
 for(int i=0;i<200;i++){
  start(true);run(60000);CHECK(adv && !cmd);                     /* DRONES: one worker */
  s_run=false;run(3000);CHECK(adv);start(true);run(4000);CHECK(adv);
  s_run=false;run(4900);CHECK(adv);run(200);CHECK(!adv && !cmd);  /* left */
  start(false);run(60000);CHECK(adv && cmd);                     /* a head */
  s_passive=true;run(5100);CHECK(adv && !cmd);                   /* it left, an observer did not */
  s_passive=false;if(!cmd){cmd=&cmd;c0=0;made++;}run(9000);CHECK(cmd);
  s_run=false;run(4980);s_starting=true;run(9000);CHECK(adv && cmd); /* a start is at it */
  start(false);s_starting=false;run(100);CHECK(adv && cmd);
  s_run=false;run(5100);CHECK(!adv && !cmd);
 }
 CHECK(made==gone && made==200*4);
 return 0;
}
''')

if __name__ == '__main__':
    unittest.main()
