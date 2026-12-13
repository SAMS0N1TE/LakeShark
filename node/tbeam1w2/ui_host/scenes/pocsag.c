/* POCSAG host scenes: pages put straight into PV, as the decoder would */
#include "napp.h"
#include "app_host.h"
#include "pg_view.h"

static void page(uint32_t cap, char kind, unsigned func, unsigned len)
{
    pg_lock();
    pg_page_t *p = &PV.recent[PV.head];
    memset(p, 0, sizeof(*p));
    p->napp_ms = host_ms(); p->capcode = cap; p->kind = kind; p->func = (uint8_t)func; p->len = len;
    p->rssi = -872; p->fixes = 1; p->utc = true; p->h = 0; p->m = 51; p->s = (uint8_t)(host_ms() / 1000 % 60);
    PV.head = (uint8_t)((PV.head + 1) % PG_RECENT);
    if(PV.count < PG_RECENT) PV.count++;
    PV.pages++; PV.syncs++; PV.batches += 2; PV.codewords += 32; PV.change++;
    pg_unlock();
}

void scene(void)
{
    host_set_ms(100000);
    host_shot("01_board_stopped");
    PV.state = PG_LISTENING; PV.rssi_now = -1104; PV.floor = -1110;
    host_shot("02_board_listening");
    page(1234567, 'A', 3, 42);
    host_set_ms(host_ms() + 4000);
    page(208, 'N', 0, 10);
    host_set_ms(host_ms() + 3000);
    host_shot("03_board_two");
    PV.state = PG_SYNCED;
    page(1999875, 'A', 3, 77);
    host_run("04_board_new_page", 1600, 33);
    host_shot("05_board");
    for(int i = 0; i < 40; i++) PV.activity[i] = (uint16_t)(i % 7 == 0 ? 48 : i % 3 ? 0 : 16);
    PV.activity_head = 39;
    PV.top_count = 3;
    PV.top[0] = (pg_cap_t){1999875, 14, 0}; PV.top[1] = (pg_cap_t){1234567, 6, 0}; PV.top[2] = (pg_cap_t){208, 2, 0};
    host_key(UI_RIGHT); host_shot("06_feed");
    host_key(UI_OK); host_shot("07_detail"); host_key(UI_BACK);
    host_key(UI_RIGHT); host_shot("08_stats");
    host_key(UI_CFG); host_shot("09_config");
}
